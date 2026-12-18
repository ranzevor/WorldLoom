"""Assemble the immutable payload and its paged directory in one pass."""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

PAGE = 256 * 1024
LIMIT = 16 * 1024 * 1024


def inputs(root):
    for source in sorted(root.rglob("*"), key=lambda path:path.relative_to(root).as_posix()):
        if source.is_symlink() or getattr(source, "is_junction", lambda:False)():
            raise ValueError("Resource links are not supported")
        if source.is_dir():
            continue
        name = source.relative_to(root).as_posix()
        if (not source.is_file() or not source.resolve().is_relative_to(root)
                or len(name)>512 or ".." in name
                or not re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9_.-]*(/[a-zA-Z0-9_-][a-zA-Z0-9_.-]*)*", name)):
            raise ValueError("Invalid resource name: "+name)
        yield source, name.encode("ascii")


def pack(root, output):
    if output.resolve().is_relative_to(root) or output.is_symlink():
        raise ValueError("Resource destination must be outside the input directory")
    entries=bytearray()
    digests=bytearray()
    count=0
    pending=bytearray()
    sha=hashlib.sha256()
    with output.open("wb") as sink:
        def flush():
            if not pending:
                return
            sha.update(pending)
            digests.extend(hashlib.sha256(pending).digest())
            sink.write(pending)
            pending.clear()

        for source,label in inputs(root):
            start=sink.tell()+len(pending)
            with source.open("rb") as stream:
                while data:=stream.read(PAGE-len(pending)):
                    pending.extend(data)
                    if len(pending)==PAGE:
                        flush()
            size=sink.tell()+len(pending)-start
            entries.extend(struct.pack("<QQH",start,size,len(label)))
            entries.extend(label)
            count+=1
        flush()
        if not count:
            raise ValueError("Empty resource directory")
        index=struct.pack("<8sQIII",b"WLRES1\r\n",sink.tell(),PAGE,len(digests)//32,count)+digests+entries
        if len(index)>LIMIT:
            raise ValueError("Resource directory too large")
        sink.write(index)
        sha.update(index)
    return {"file":output.name, "sha256":"sha256:"+sha.hexdigest(),
            "index_bytes":str(len(index)), "index_sha256":"sha256:"+hashlib.sha256(index).hexdigest()}


if __name__=="__main__":
    print(json.dumps(pack(Path(sys.argv[1]).resolve(),Path(sys.argv[2])),separators=(",",":")))
