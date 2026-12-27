"""Entry point: python -m delta_ui --binary builds/build_main/delta --workspace ."""

from __future__ import annotations

import argparse
import os
import shutil
import sys
from pathlib import Path

from .server import UIApp, create_server


def resolve_binary(workspace: Path, given: str | None) -> Path:
    candidate = given or os.environ.get("DELTA_BINARY")
    if candidate:
        p = Path(candidate)
        if not p.is_absolute():
            ws_candidate = (workspace / p)
            p = ws_candidate if ws_candidate.exists() else p
        if p.exists():
            return p.resolve()
        found = shutil.which(str(p))
        if found:
            return Path(found)
        return p
    for rel in ("builds/build_main/delta", "build/delta"):
        p = workspace / rel
        if p.is_file():
            return p.resolve()
    found = shutil.which("delta")
    return Path(found) if found else (workspace / "builds" / "build_main" / "delta")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="delta-ui", description="Delta DEM UI workbench server")
    parser.add_argument("--binary", help="path to the delta CLI binary (default: workspace builds/build_main/delta)")
    parser.add_argument("--workspace", default=".", help="workspace root (scenarios, examples, output)")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--allow-remote", action="store_true",
                        help="explicitly allow binding to a non-loopback address")
    parser.add_argument("--examples", help="examples/templates directory (default <workspace>/examples)")
    parser.add_argument("--dist", help="frontend dist directory (default ui/web/dist)")
    args = parser.parse_args(argv)

    workspace = Path(args.workspace).resolve()
    if not workspace.is_dir():
        parser.error(f"workspace not found: {workspace}")
    if args.host not in ("127.0.0.1", "localhost", "::1") and not args.allow_remote:
        parser.error("refusing to bind a non-loopback host without --allow-remote")
    binary = resolve_binary(workspace, args.binary)
    examples = Path(args.examples).resolve() if args.examples else None
    if examples is None:
        default_examples = os.environ.get("DELTA_UI_DEFAULT_EXAMPLES")
        if default_examples and Path(default_examples).is_dir():
            examples = Path(default_examples).resolve()
    dist = Path(args.dist).resolve() if args.dist else None
    app = UIApp(workspace, str(binary), examples_dir=examples, dist_dir=dist)
    server = create_server(app, args.host, args.port)
    url_host = "127.0.0.1" if args.host in ("0.0.0.0", "::") else args.host
    print(f"Delta UI workbench: http://{url_host}:{server.server_address[1]}/")
    print(f"  workspace: {workspace}")
    print(f"  binary:    {binary}" + ("" if Path(binary).exists() else "  (NOT FOUND)"))
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nshutting down")
    finally:
        try:
            app.jobs.shutdown()
        finally:
            server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
