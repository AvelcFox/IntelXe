#!/usr/bin/env python3
"""Parse kmutil libraries output (XML plist or text) and cross-check OSBundleLibraries."""

import json
import plistlib
import re
import sys
from pathlib import Path


def parse_info_plist(plist_path: Path) -> dict[str, str]:
    data = plistlib.loads(plist_path.read_bytes())
    libs = data.get("OSBundleLibraries", {})
    return {str(k): str(v) for k, v in libs.items()}


def parse_kmutil_output(txt_path: Path, xml_path: Path | None) -> dict:
    providers: dict[str, dict] = {}
    missing_symbols: list[str] = []
    ambiguous: list[str] = []
    raw_text = txt_path.read_text(encoding="utf-8", errors="replace") if txt_path.exists() else ""

    if xml_path and xml_path.exists() and xml_path.stat().st_size > 0:
        try:
            plist_data = plistlib.loads(xml_path.read_bytes())
            if isinstance(plist_data, dict):
                libs_dict = plist_data.get("OSBundleLibraries", plist_data)
                if isinstance(libs_dict, dict):
                    for key, val in libs_dict.items():
                        if isinstance(val, str):
                            providers[str(key)] = {"version": val, "symbols": []}
                        elif isinstance(val, dict):
                            providers[str(key)] = {
                                "version": str(val.get("CFBundleVersion", val.get("version", "unknown"))),
                                "symbols": list(val.get("symbols", [])) if isinstance(val.get("symbols"), list) else [],
                            }
        except Exception:
            pass

    if not providers and raw_text:
        # Fallback text parsing for bundle IDs like com.apple.kpi.* / com.apple.iokit.*
        for line in raw_text.splitlines():
            m = re.search(r"(com\.apple\.[A-Za-z0-9_.-]+)", line)
            if m:
                bid = m.group(1)
                if bid not in providers:
                    providers[bid] = {"version": "detected-in-text", "symbols": []}
            if "missing" in line.lower() or "unresolved" in line.lower() or "not found" in line.lower():
                missing_symbols.append(line.strip())
            if "ambiguous" in line.lower() or "duplicate" in line.lower():
                ambiguous.append(line.strip())

    return {
        "providers": providers,
        "missing_symbols": missing_symbols,
        "ambiguous": ambiguous,
    }


def main() -> int:
    if len(sys.argv) < 4:
        print("Usage: parse_kmutil_libraries.py <Info.plist> <kpi-resolution.txt> <out-dir> [kpi-resolution.xml]")
        return 2

    plist_path = Path(sys.argv[1])
    txt_path = Path(sys.argv[2])
    out_dir = Path(sys.argv[3])
    xml_path = Path(sys.argv[4]) if len(sys.argv) > 4 else None

    declared = parse_info_plist(plist_path)
    parsed = parse_kmutil_output(txt_path, xml_path)
    providers = parsed["providers"]

    comparison = []
    for bid, ver in sorted(declared.items()):
        found = bid in providers
        comparison.append({
            "bundle_id": bid,
            "declared_version": ver,
            "provider_found": found,
            "provider_info": providers.get(bid, None),
            "status": "PASS" if found else "UNVERIFIED",
        })

    result = {
        "declared_libraries": declared,
        "detected_providers": providers,
        "comparison": comparison,
        "missing_symbols": parsed["missing_symbols"],
        "ambiguous": parsed["ambiguous"],
    }

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "kpi-provider-map.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")

    md = ["# KPI Resolution Summary (CI Runner)", ""]
    md.append("| Dependency bundle | Declared version | Provider found | Result |")
    md.append("|---|---|---|---|")
    for row in comparison:
        md.append(f"| `{row['bundle_id']}` | `{row['declared_version']}` | {row['provider_found']} | **{row['status']}** |")
    md.append("")
    md.append(f"- Detected providers count: {len(providers)}")
    md.append(f"- Missing/unresolved lines: {len(parsed['missing_symbols'])}")
    md.append(f"- Ambiguous lines: {len(parsed['ambiguous'])}")
    (out_dir / "kpi-resolution-summary.md").write_text("\n".join(md) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
