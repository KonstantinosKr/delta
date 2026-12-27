"""Self-contained HTML run report generator (stdlib only)."""

from __future__ import annotations

import html
import json
from typing import Any, Dict


def _h(v: Any) -> str:
    return html.escape(str(v if v is not None else ""))


def generate_report(info: Dict[str, Any], scenario: Dict[str, Any], run_id: str) -> str:
    summary = info.get("summary") or {}
    files = info.get("files") or {}
    frames = files.get("frames") or []
    contacts = files.get("contactLogs") or []
    base = f"/api/runs/{_h(run_id)}/files"
    metrics = [
        ("status", info.get("status")),
        ("scenario", info.get("scenarioName")),
        ("particles", summary.get("particles")),
        ("obstacles", summary.get("obstacles")),
        ("steps", summary.get("steps")),
        ("dt", summary.get("dt")),
        ("contacts", summary.get("contacts")),
        ("maxForce", summary.get("maxForce")),
        ("maxVelocity", summary.get("maxVelocity")),
        ("finite", summary.get("finite")),
        ("wallTimeSeconds", summary.get("wallTimeSeconds")),
        ("gitCommit", summary.get("gitCommit")),
        ("buildVersion", summary.get("buildVersion")),
        ("seed", summary.get("seed")),
        ("backend", summary.get("backend")),
        ("mode", summary.get("mode")),
        ("collisionModel", summary.get("collisionModel")),
    ]
    rows = "\n".join(
        f"<tr><th>{_h(k)}</th><td>{_h(v)}</td></tr>" for k, v in metrics
    )
    frame_links = "".join(
        f'<li><a href="{base}/frames/{_h(name)}">{_h(name)}</a></li>' for name in frames
    ) or "<li class=\"text-muted\">No frames were written (saveEvery=0?).</li>"
    contact_links = "".join(
        f'<li><a href="{base}/frames/{_h(name)}">{_h(name)}</a></li>' for name in contacts
    ) or "<li class=\"text-muted\">No contact log snapshots.</li>"
    pvd = files.get("pvd")
    pvd_link = f'<p><a class="btn btn-sm btn-outline-primary" href="{base}/frames/{_h(pvd)}">Download PVD</a></p>' if pvd else ""
    report = f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Delta run report — {_h(run_id)}</title>
<style>
body{{font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;margin:2rem auto;max-width:960px;padding:0 1rem;color:#1f2937;background:#f8fafc}}
h1{{font-size:1.6rem;margin-bottom:.2rem}} h2{{font-size:1.15rem;margin-top:2rem}}
.muted{{color:#64748b}} table{{border-collapse:collapse;width:100%;background:#fff}}
th,td{{border:1px solid #dbe3ee;padding:.45rem .6rem;text-align:left;font-size:.92rem;vertical-align:top}}
th{{background:#eef2f7;width:220px}} pre{{background:#0f172a;color:#e2e8f0;padding:1rem;border-radius:8px;overflow:auto;font-size:.85rem}}
.btn{{display:inline-block;padding:.35rem .6rem;border:1px solid #2563eb;border-radius:6px;color:#2563eb;text-decoration:none;font-size:.85rem}}
</style>
</head>
<body>
<h1>Delta DEM run report</h1>
<p class="muted">Run <code>{_h(run_id)}</code> · generated from scenario JSON and CLI summary — reproducible and shareable.</p>
<h2>Run summary</h2>
<table>{rows}</table>
{pvd_link}
<h2>Frames ({len(frames)})</h2>
<ul>{frame_links}</ul>
<h2>Contact snapshots ({len(contacts)})</h2>
<ul>{contact_links}</ul>
<h2>Scenario</h2>
<pre>{_h(json.dumps(scenario, indent=2))}</pre>
<h2>Summary JSON</h2>
<pre>{_h(json.dumps(summary, indent=2)) if summary else "No summary.json was produced."}</pre>
<h2>Run log (tail)</h2>
<pre>{_h(chr(10).join(info.get("logTail") or []))}</pre>
</body>
</html>
"""
    return report
