"""Local MCP workspace for native extensions. Started by the owner over stdio."""
import argparse
import base64
import binascii
import hashlib
import json
import os
from pathlib import Path
from contextlib import contextmanager
import re
import shutil
import subprocess
import sys

PROTOCOLS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
NAME = re.compile(r"[a-z][a-z0-9_.-]{0,95}")
PART = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,144}")
RESERVED = re.compile(r"(?:con|prn|aux|nul|com[0-9]|lpt[0-9])(?:\.|$)", re.I)
SOURCE = "worldloom_extension_source"
BUILD = "worldloom_extension_build"
SHIP = "worldloom_extension_install"
RETIRE = "worldloom_extension_retire"
DATA = "worldloom_extension_data"
ROLES = {
    "director": (SOURCE, DATA, BUILD, SHIP, RETIRE),
    "extension": (SOURCE, DATA),
    "data": (DATA,),
    "build": (BUILD,),
    "release": (SHIP, RETIRE),
    "visual": (SOURCE,),
    "interaction": (SOURCE,),
}
TEXT = {"type":"string"}
IDENTITY = {"type":"string","pattern":"^[a-z][a-z0-9_.-]{0,95}$"}
NATURAL = {"type":"integer","minimum":0}


def describe(name, purpose, properties, required, destructive=False):
    return {"name":name,"description":purpose,"inputSchema":{
        "type":"object","properties":{"extension":IDENTITY,**properties},
        "required":["extension",*required],"additionalProperties":False},
        "annotations":{"readOnlyHint":False,"openWorldHint":False,"destructiveHint":destructive}}


def definitions():
    files = {"op":{"enum":["list","read","write","edit","remove"]},"path":TEXT,
             "content":TEXT,"encoding":{"enum":["text","base64"]},"expected":TEXT,
             "offset":NATURAL,"length":NATURAL,"changes":{"type":"array","minItems":1,
                "items":{"type":"object","properties":{"from":TEXT,"to":TEXT,"count":NATURAL},
                         "required":["from","to"],"additionalProperties":False}}}
    return {
        SOURCE:describe(SOURCE,"Access one extension's sources. Paths are relative to that extension. "
            "Read returns an etag. Supply expected with write, edit or remove, using new when creating a file. "
            "A read slice uses byte offsets and base64.",files,["op"],True),
        DATA:describe(DATA,"Read and author the extension's data directory with relative paths. "
            "Use expected=new for creation or the read etag to replace.",files,["op"],True),
        BUILD:describe(BUILD,"Build a release from the selected source with the locally configured SDK.",
                       {"jobs":{"type":"integer","minimum":1,"maximum":32}},[]),
        RETIRE:describe(RETIRE,"Remove the files owned by one superseded installed release. "
                        "Requires an installed successor and no live users in the configured workspaces. "
                        "discard_unpinned_history permits retiring a binary named only by superseded draft revisions.",
                        {"version":TEXT,"platform":TEXT,"discard_unpinned_history":{"type":"boolean"}},["version","platform"],True),
        SHIP:describe(SHIP,"Install a previously built extension version into this runtime's module catalog.",
                      {"version":TEXT},["version"]),
    }


def safe_name(name):
    if not isinstance(name,str) or not PART.fullmatch(name) or ".." in name or name.endswith(".") or RESERVED.match(name):
        raise ValueError("Invalid source path component")
    return name


def under(root, relative):
    if not isinstance(relative,str) or not relative or len(relative)>512:
        raise ValueError("Expected a relative file path")
    path=root
    for piece in relative.split("/"):
        path=path/safe_name(piece)
        if path.is_symlink() or getattr(path,"is_junction",lambda:False)():
            raise ValueError("Linked paths are outside the workspace")
    resolved=path.resolve()
    if not resolved.is_relative_to(root) or resolved==root:
        raise ValueError("Path outside workspace")
    return resolved


def etag(content):
    return "sha256:"+hashlib.sha256(content).hexdigest()


def file_etag(path):
    digest=hashlib.sha256()
    with path.open("rb") as stream:
        for part in iter(lambda:stream.read(256*1024), b""):
            digest.update(part)
    return "sha256:"+digest.hexdigest()


def sdk_directory(explicit, build):
    configured=os.environ.get("WorldLoom_DIR")
    base=Path(__file__).resolve().parents[3]
    choices=[explicit] if explicit else ([build/"sdk"] if build else [])+(
        [Path(configured)] if configured else [])+sorted(base.glob("lib*/cmake/WorldLoom"))+sorted(base.glob("lib/*/cmake/WorldLoom"))
    for path in choices:
        if path and (path/"WorldLoomConfig.cmake").is_file(): return path.resolve()
    return None


def installed_root(sdk, build):
    if sdk and sdk.parent.name=="cmake":
        for directory in sdk.parents:
            if directory.name in ("lib","lib32","lib64"):return directory.parent/"bin"/"extensions"
    return build/"extensions" if build else None


@contextmanager
def retiring(manifest):
    if os.name=="nt":
        import ctypes
        from ctypes import wintypes
        api=ctypes.WinDLL("kernel32",use_last_error=True)
        create=api.CreateFileW
        create.restype=wintypes.HANDLE
        create.argtypes=[wintypes.LPCWSTR,wintypes.DWORD,wintypes.DWORD,wintypes.LPVOID,
                         wintypes.DWORD,wintypes.DWORD,wintypes.HANDLE]
        handle=create(str(manifest),0x10000,0x5,None,3,0x80,None)
        if handle==ctypes.c_void_p(-1).value:raise ValueError("Extension release is in use or unavailable")
        try:yield
        finally:api.CloseHandle(wintypes.HANDLE(handle))
    else:
        import fcntl
        with manifest.open("rb") as handle:
            fcntl.flock(handle.fileno(),fcntl.LOCK_EX|fcntl.LOCK_NB)
            yield


def documents(value):
    stack=[value]
    while stack:
        node=stack.pop()
        if isinstance(node,dict):
            yield node
            stack.extend(node.values())
        elif isinstance(node,list):stack.extend(node)


def needs_release(value,name,version):
    for node in documents(value):
        for family in ("native_extensions","native_lock","requires"):
            references=node.get(family)
            if not isinstance(references,list):continue
            if any(isinstance(dep,dict) and dep.get("id")==name and dep.get("version")==version
                    for dep in references):return True
    return False


def protect_dependencies(project, name, version, discard_history):
    def read(relative):
        file=under(project,relative)
        return json.loads(file.read_text(encoding="utf-8-sig")) if file.is_file() else {}
    state=read("workbench.json")
    live=read("hosted_worlds/manifest.json")
    if not state and not live:raise ValueError("A persisted workspace is required for retirement")
    if needs_release(live,name,version):
        raise ValueError("A saved world, checkpoint, or collaboration still requires this release")
    drafts=state.pop("drafts",[])
    if needs_release(state,name,version):
        raise ValueError("A registered definition or release requires this version")
    pins=set()
    for doc in documents([state.get("releases",[]),live,[x.get("origin") for x in drafts]]):
        ref=doc.get("resource")
        if isinstance(ref,dict) and ref.get("kind")=="world_draft" and "revision" in doc:
            pins.add((ref.get("id"),str(doc["revision"])))
    for item in drafts:
        draft_id=item["resource"]["id"]
        head=str(item["latest_revision"])
        for entry in item["revisions"]:
            if not needs_release(entry,name,version):continue
            revision=str(entry["draft"]["revision"])
            if revision==head or (draft_id,revision) in pins:
                raise ValueError("A draft head, branch origin or published revision requires this version")
            if not discard_history:
                raise ValueError("An unpinned historical revision names this version")


class Workshop:
    def __init__(self, options):
        self.workspace=options.workspace.resolve()
        self.build=options.build.resolve() if options.build else None
        self.sdk=sdk_directory(options.sdk,self.build)
        self.catalog=options.catalog.resolve() if options.catalog else installed_root(self.sdk,self.build)
        self.projects=[path.resolve() for path in options.project]
        self.packages=[path.resolve() for path in options.packages]
        self.role=options.role
        self.tools={name:definitions()[name] for name in ROLES[options.role]}
        self.initialized=False

    def files(self, root, args):
        op=args["op"]
        relative=args.get("path")
        if op=="list":
            folder=under(root,relative) if relative else root
            rows=[]
            for path in sorted(folder.rglob("*")):
                if not path.is_file() or path.is_symlink(): continue
                name=path.relative_to(root).as_posix()
                if path.resolve()!=under(root,name): continue
                rows.append({"path":name,"size":path.stat().st_size})
            return {"files":rows}
        file=under(root,relative)
        if file.exists() and (not file.is_file() or file.stat().st_nlink!=1):
            raise ValueError("Expected a regular file")
        current=file.read_bytes() if file.exists() else None
        tag=etag(current) if current is not None else "new"
        if op=="read":
            if current is None: raise ValueError("File not found")
            byte_range="offset" in args or "length" in args
            encoded=byte_range or args.get("encoding")=="base64"
            start=args.get("offset",0)
            end=start+args.get("length",len(current))
            if start<0 or start>len(current) or end<start: raise ValueError("Invalid byte range")
            part=current[start:end]
            return {"path":relative,"etag":tag,"size":len(current),
                    "encoding":"base64" if encoded else "text",
                    "content":base64.b64encode(part).decode("ascii") if encoded else part.decode("utf-8")}
        if args.get("expected")!=tag:
            raise ValueError("File has changed or expected etag is missing")
        if op=="remove":
            if current is None: raise ValueError("File not found")
            file.unlink()
            return {"removed":relative}
        if op=="write":
            raw=args["content"]
            data=base64.b64decode(raw,validate=True) if args.get("encoding")=="base64" else raw.encode("utf-8")
        elif op=="edit" and current is not None and args.get("changes"):
            body=current.decode("utf-8")
            for change in args["changes"]:
                old=change["from"]
                if not old or old not in body: raise ValueError("Source edit has no matching text")
                body=body.replace(old,change["to"],change.get("count",-1))
            data=body.encode("utf-8")
        else: raise ValueError("Unsupported source operation")
        file.parent.mkdir(parents=True,exist_ok=True)
        file.write_bytes(data)
        return {"path":relative,"size":len(data),"etag":etag(data)}

    def run(self, command, directory):
        # Keep compiler output separate from the JSON-RPC transport.
        result=subprocess.run(command,cwd=directory,stdin=subprocess.DEVNULL,shell=False,
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT,check=False)
        if result.returncode:
            output=result.stdout.decode("utf-8","replace")
            output="\n".join(line for line in output.splitlines() if
                "including file:" not in line and "包含文件:" not in line)
            for path, label in [(self.workspace,"<sources>"),(self.build,"<build>"),(Path.home(),"<home>")]:
                output=output.replace(str(path),label).replace(path.as_posix(),label)
            raise ValueError(output[-9200:] or "Compiler failed")

    def release(self, name, root, args, install):
        if not self.build: raise ValueError("This workspace has no configured SDK")
        manifest=json.loads(under(root,"extension.json").read_text(encoding="utf-8-sig"))
        version=manifest["version"]
        if manifest["id"]!=name or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+",version):
            raise ValueError("Extension and release must match their source directory")
        folder=under(self.build,"extensions-build/"+name)
        sdk=self.sdk
        cmake=shutil.which("cmake")
        if not cmake or not sdk or not self.catalog:
            raise ValueError("A WorldLoom SDK and CMake are required")
        if install:
            if version!=args.get("version"): raise ValueError("Requested release is not current")
            assembled=under(folder,"extensions/"+name+"/"+version)
            releases=list(assembled.glob("*/extension.json"))
            if len(releases)!=1: raise ValueError("Build this release before installing it")
            release=json.loads(releases[0].read_text(encoding="utf-8"))
            if release.get("id")!=name or release.get("version")!=version:
                raise ValueError("Unexpected release identity")
            target=under(self.catalog,name+"/"+version+"/"+safe_name(release["platform"]))
            installed=target/"extension.json"
            if installed.exists():
                if installed.read_bytes()!=releases[0].read_bytes():
                    raise ValueError("Installed versions are immutable. Select a new release version")
            else:
                self.run([cmake,"--install",str(folder),"--prefix",str(self.build),"--config","Release"],root)
            return {"extension":name,"version":version,"installed":True,"platform":release["platform"]}
        jobs=args.get("jobs",2)
        if type(jobs)!=int or not 1<=jobs<=32: raise ValueError("Invalid job count")
        args=[cmake,"-G","Ninja","-S",str(root),"-B",str(folder),
              "-DCMAKE_BUILD_TYPE=Release","-DCMAKE_TRY_COMPILE_CONFIGURATION=Release",
              "-DWorldLoom_DIR="+str(sdk),"-DWORLDLOOM_EXTENSION_ROOT="+str(folder/"extensions"),
              "-DWORLDLOOM_EXTENSION_CATALOG="+str(self.catalog),
              "-DWORLDLOOM_EXTENSION_INSTALL_DIR="+self.catalog.as_posix()]
        zig=self.build/"toolchains"/"wasm"/"ziglang"/("zig.exe" if os.name=="nt" else "zig")
        if zig.is_file(): args.append("-DWORLDLOOM_WASM_COMPILER="+str(zig))
        self.run(args,root)
        self.run([cmake,"--build",str(folder),"--config","Release","--parallel",str(jobs)],root)
        return {"extension":name,"version":version,"built":True}

    def retire(self, name, root, args):
        if not self.build: raise ValueError("No local catalog configured")
        manifest=json.loads(under(root,"extension.json").read_text(encoding="utf-8"))
        version=args["version"]
        target=safe_name(args["platform"])
        if manifest["id"]!=name or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+",version):
            raise ValueError("Invalid release identity")
        if tuple(map(int,version.split(".")))>=tuple(map(int,manifest["version"].split("."))):
            raise ValueError("Only a superseded release can be retired")
        if not self.catalog or not self.projects:
            raise ValueError("Use --project for each workspace consuming the catalog")
        modules=under(self.catalog,name)
        successor=under(modules,manifest["version"]+"/"+target+"/extension.json")
        current=json.loads(successor.read_text(encoding="utf-8"))
        if current["id"]!=name or current["version"]!=manifest["version"] or current["platform"]!=target:
            raise ValueError("Current release must be installed first")
        discard=args.get("discard_unpinned_history") is True
        old=under(modules,version+"/"+target+"/extension.json")
        release=json.loads(old.read_text(encoding="utf-8"))
        with retiring(old):
            for project in self.projects:protect_dependencies(project,name,version,discard)
            for package_root in self.packages:
                for file in package_root.glob("*/package.manifest.json"):
                    if needs_release(json.loads(file.read_text(encoding="utf-8-sig")),name,version):
                        raise ValueError("A local package depends on this version")
            for file in self.catalog.glob("*/*/"+target+"/extension.json"):
                if file==old:continue
                if needs_release(json.loads(file.read_text(encoding="utf-8-sig")),name,version):
                    raise ValueError("An installed extension depends on this version")
            self.remove_release(modules,name,version,target,release)
        staging=under(self.build,"extensions-build/"+name+"/extensions/"+name)
        if under(staging,version+"/"+target+"/extension.json").is_file():
            self.remove_release(staging,name,version,target)
        return {"retired":version,"extension":name,"platform":target}

    def remove_release(self, modules, name, version, target, release=None):
        folder=under(modules,version+"/"+target)
        catalog=under(folder,"extension.json")
        if release is None:release=json.loads(catalog.read_text(encoding="utf-8"))
        if release["id"]!=name or release["version"]!=version or release["platform"]!=target:
            raise ValueError("Installed identity mismatch")
        files=[]
        for area in ("runtime","studio","resources"):
            if area in release:
                binary=release[area]
                files.append((under(folder,safe_name(binary["file"])),binary["sha256"]))
        for area in ("editor","client","api"):
            for item,digest in release.get(area,{}).items():
                files.append((under(folder,area+"/"+item),digest))
        for path,digest in files:
            if not path.is_file() or file_etag(path)!=digest:
                raise ValueError("Installed file differs from the release")
        parents={folder,folder.parent}
        for path,_ in files:
            path.unlink()
            parent=path.parent
            while parent!=folder:
                parents.add(parent)
                parent=parent.parent
        catalog.unlink()
        for parent in sorted(parents,key=lambda entry:len(entry.parts),reverse=True):
            if parent.is_relative_to(modules) and parent!=modules and not any(parent.iterdir()):
                parent.rmdir()

    def call(self, tool, args):
        if tool not in self.tools: raise ValueError("Tool outside this local role")
        schema=self.tools[tool]["inputSchema"]
        if set(args)-set(schema["properties"]) or set(schema["required"])-set(args):
            raise ValueError("Missing or unexpected arguments")
        name=args["extension"]
        if not NAME.fullmatch(name): raise ValueError("Invalid extension name")
        root=under(self.workspace,name)
        if self.role in ("interaction","visual") and tool==SOURCE:
            root=under(root,"client")
        if tool==DATA: root=under(root,"data")
        if tool in (DATA,SOURCE): return self.files(root,args)
        if tool==RETIRE: return self.retire(name,root,args)
        return self.release(name,root,args,tool==SHIP)

    def dispatch(self, packet):
        method=packet.get("method")
        if "id" not in packet: return None
        reply={"jsonrpc":"2.0","id":packet["id"]}
        params=packet.get("params",{})
        if method=="initialize":
            self.initialized=True
            version=params.get("protocolVersion")
            result={"protocolVersion":version if version in PROTOCOLS else PROTOCOLS[0],
                    "capabilities":{"tools":{}},"serverInfo":{"name":"worldloom-workshop-"+self.role,"version":"1.0.0"}}
        elif method=="ping": result={}
        elif not self.initialized:
            return {**reply,"error":{"code":-32002,"message":"Initialize the workspace first"}}
        elif method=="tools/list": result={"tools":list(self.tools.values())}
        elif method=="tools/call":
            try:
                content={"ok":True,**self.call(params["name"],params.get("arguments",{}))}
            except OSError as issue:
                content={"ok":False,"error":issue.strerror or "Filesystem error"}
            except (KeyError,ValueError,TypeError,AttributeError,binascii.Error) as issue:
                content={"ok":False,"error":str(issue)}
            result={"isError":not content["ok"],"structuredContent":content,
                    "content":[{"type":"text","text":json.dumps(content,ensure_ascii=False,separators=(",",":"))}]}
        else: return {**reply,"error":{"code":-32601,"message":"Unknown method"}}
        return {**reply,"result":result}


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--workspace",type=Path,required=True)
    parser.add_argument("--build",type=Path)
    parser.add_argument("--sdk",type=Path)
    parser.add_argument("--catalog",type=Path)
    parser.add_argument("--project",type=Path,action="append",default=[])
    parser.add_argument("--packages",type=Path,action="append",default=[])
    parser.add_argument("--role",required=True,choices=ROLES)
    host=Workshop(parser.parse_args())
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    for line in sys.stdin:
        try:
            request=json.loads(line)
            if not isinstance(request,dict) or request.get("jsonrpc")!="2.0": raise ValueError()
            reply=host.dispatch(request)
        except (ValueError,TypeError):
            reply={"jsonrpc":"2.0","id":None,"error":{"code":-32600,"message":"Invalid request"}}
        if reply is not None:
            print(json.dumps(reply,ensure_ascii=False,separators=(",",":")),flush=True)


if __name__=="__main__":
    main()
