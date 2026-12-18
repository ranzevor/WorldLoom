"""Spherical bindings, model pins and live author edits."""
from copy import deepcopy
from pathlib import Path
import sys
import uuid

from reference_game_packages import ROOT, call, launch, rpc


def spheres(preview, models):
    def binding(key, name, field, inputs):
        return dict(id=key, model="sphere." + name, version=1, entity=1, field=field, inputs=inputs)

    course = ["self:1", "self:2", "self:3", "const:2000"]
    bindings = [
        binding("lat", "latitude", 1, course), binding("lon", "longitude", 2, course),
        binding("heading", "bearing", 3, course),
        binding("season", "declination", 4, ["time", "const:360", "const:23000", "const:90000"]),
        binding("east", "elevation", 5, ["self:1", "self:2", "result:season", "time", "const:24", "const:0"]),
        binding("west", "elevation", 6, ["self:1", "self:2", "const:0", "time", "const:24", "const:180000"]),
        binding("sun", "light", 7, ["result:west", "const:1000"]),
        binding("arc", "distance", 8, ["self:1", "self:2", "result:lat", "result:lon", "const:6371"]),
    ]
    names = ["纬度", "经度", "航向", "赤纬", "甲星高度", "乙星高度", "光照", "航程"]
    needed = sorted({b["model"] for b in bindings})
    dependencies = {entry["id"]: entry for key in needed for entry in models[key]["native_extensions"]}
    source = dict(native_extensions=list(dependencies.values()), kind="blueprint", title="geometry", summary="angular boundary conditions", missing=[],
                  fields=[dict(name=n, unit="") for n in names], links=[], laws=[],
                  entities=[dict(name="point", values=[0, 179000, 90000, 0, 0, 0, 0, 0])],
                  computation=dict(models=[models[n]["model"] for n in needed],
                                   bindings=bindings))
    def view(steps):
        return preview(source, steps)["preview"]["entities"][0]["fields"]

    east = view(1)
    assert east["经度"] == -179000 and east["纬度"] == 0 and east["航程"] == 222
    assert east["赤纬"] == 23000 and east["甲星高度"] < 0 < east["乙星高度"] and east["光照"] == 1000
    assert view(13)["甲星高度"] > 0 and view(181)["赤纬"] == -23000
    assert view(180)["经度"] == 179000
    source["entities"][0]["values"][:3] = [89000, 0, 0]
    polar = view(1)
    assert polar["纬度"] == 89000 and polar["航向"] == 180000 and polar["经度"] == -180000
    assert view(2)["纬度"] == 87000
    invalid = deepcopy(source)
    invalid["computation"]["models"][0]["inputs"].reverse()
    preview(invalid, 1, 400)
    return source


def check(host):
    options = ["--manual-world-clock"]
    if len(sys.argv) > 2:
        options.extend(["--extensions-dir", str(Path(sys.argv[2]).resolve())])
    with launch(host, ROOT, options,
                studio=True) as (url, author, _):
        def post(action, expected=200, **args):
            if args.get("op") in {"save", "publish", "create", "edit", "undo", "redo", "step", "apply"}:
                args["request_id"] = uuid.uuid4().hex
            return rpc(url, author, "authoring_" + action, expected, **args)

        def preview(source, steps=2, expected=200):
            return post("compose", expected, op="preview", proposal=source, steps=steps)

        def library():
            result = []
            args = {"section": "models"}
            while True:
                page = rpc(url, author, "authoring_catalog", **args)
                result.extend(page["models"])
                if "next_cursor" not in page:
                    return result
                args["cursor"] = page["next_cursor"]

        source = spheres(preview, {r["model"]["id"]: r for r in library()
                                   if r.get("native_extensions") and str(r["model"]["version"]) == "1"})
        graph = source["computation"]
        model = graph["models"][0]
        checked = rpc(url, author, "authoring_compose", op="check_model", model_spec=model,
                      native_extensions=source["native_extensions"])
        assert checked["tests_passed"] == len(model["tests"])
        trial = preview(source)
        record = post("compose", op="save", proposal=source, steps=2, preview_id=trial["preview_id"])
        saved = record["draft"]["draft"]
        ref = dict(draft_id=saved["resource"]["id"], expected_revision=str(saved["revision"]))
        restored = post("compose", op="resume", steps=2, **ref)
        assert restored["proposal"]["computation"] == graph and restored["preview_id"] == trial["preview_id"]
        catalog = library()
        assert any(r["content_id"] == checked["content_id"] and r["model"] == model for r in catalog)
        release = post("release", op="publish", confirm=True, **ref)["release"]
        key = post("release", op="create", confirm=True, world_id="geometry", release_ref=release["reference"])["world_key"]

        def edit(state, op, expected=200, **args):
            return post("trial", expected, op=op, world_key=key, draft_id=state["draft_id"],
                        expected_revision=str(state["revision"]), **args)

        original = post("trial", op="open", world_key=key)
        # AuthorMutationRule is reserved for the authoring trial.
        direct = dict(world_key=key, rule_id=str(1 << 53), parameters={"rule": original["rules"][0]})
        refused = call(url, "/api/v1/worlds/action", direct, author, 403)
        assert refused["code"] == "trial_required"
        new = deepcopy(graph)
        new["bindings"][2]["inputs"][1] = "const:0"
        edit(original, "edit", 409, edits=[dict(kind="computation", expected=None, value=new)])
        changed = edit(original, "edit", edits=[dict(kind="computation", expected=graph, value=new)])
        undo = edit(changed, "undo")
        assert undo["rules"][0]["computation"] == graph
        run = edit(edit(undo, "redo"), "step", steps=2)
        live = edit(run, "apply", confirm=True, confirmation_id=run["confirmation_id"])
        assert live["world_time"] == 0
        assert live["rules"][0]["computation"] == new
        reopening = post("compose", op="resume", world_key=key)
        assert reopening["proposal"]["computation"] == new and reopening["initial"]["world_time"] == 0


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
