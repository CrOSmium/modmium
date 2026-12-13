import argparse
import glob
import hashlib
import json
import os
import sys
import urllib.request

DEVICESETTINGS_DIR = "/var/lib/devicesettings"
PROTO_PATHS = [
    "/usr/local/share/policy-test-tool",
    os.path.dirname(os.path.abspath(__file__)),
]

DEFAULTS = {
    "URLBlocklist": [],
    "EditBookmarksEnabled": True,
    "ChromeOsMultiProfileUserBehavior": "unrestricted",
    "DeveloperToolsAvailability": 1,
    "DefaultPopupsSetting": 1,
    "AllowDeletingBrowserHistory": True,
    "AllowDinosaurEasterEgg": True,
    "IncognitoModeAvailability": 0,
    "AllowScreenLock": True,
    "PasswordManagerEnabled": True,
    "TaskManagerEndProcessEnabled": True,
    "ForceGoogleSafeSearch": False,
    "ForceYouTubeRestrict": 0,
    "EasyUnlockAllowed": True,
    "DisableSafeBrowsingProceedAnyway": False,
    "DefaultCookiesSetting": 1,
    "VmManagementCliAllowed": True,
    "WifiSyncAndroidAllowed": True,
    "DeveloperToolsDisabled": False,
    "InstantTetheringAllowed": True,
    "NearbyShareAllowed": True,
    "PrintingEnabled": True,
    "SmartLockSigninAllowed": True,
    "PhoneHubAllowed": True,
    "DnsOverHttpsMode": "automatic",
    "BrowserLabsEnabled": True,
    "SafeSitesFilterBehavior": 0,
    "SafeBrowsingProtectionLevel": 0,
    "DownloadRestrictions": 0,
    "NetworkPredictionOptions": 0,
    "ArcEnabled": True,
    "ArcPolicy": "{\"applications\":[],\"playStoreMode\":\"BLACKLIST\"}",
    "UserBorealisAllowed": True,
    "VpnConfigAllowed": True,
    "CrostiniAllowed": True,
    "SystemTerminalSshAllowed": True,
    "FastPairEnabled": True,
}

PASSTHROUGH_POLICIES = [
    "ManagedBookmarks",
    "OpenNetworkConfiguration",
    "WebAppInstallForceList",
    "DefaultPrinterSelection",
    "UserPrintersAllowed",
    "PrintingAllowedColorModes",
    "PrintingAllowedDuplexModes",
    "ScreenCaptureAllowed",
    "ScreenCaptureAllowedByOrigins",
    "TabCaptureAllowedByOrigins",
    "WindowCaptureAllowedByOrigins",
    "SameOriginTabCaptureAllowedByOrigins",
    "DesktopCaptureAllowedByOrigins",
    "AutoSelectCertificateForUrls",
    "CACertificates",
    "CACertificatesWithConstraints",
    "RequiredClientCertificateForUser",
]

# we force install the modmium-launcher PWA
# so skids don't have to install it themselves.
LAUNCHER_WEB_APP = {
    "url": "http://127.0.0.1:7373/",
    "default_launch_container": "window",
    "create_desktop_shortcut": True,
}


def _value_of(entry):
    if isinstance(entry, dict) and "value" in entry:
        return entry["value"]
    return entry


def _policy_containers(policy_source):
    pv = policy_source.get("policyValues") if isinstance(policy_source, dict) else None
    pv_chrome = pv.get("chrome") if isinstance(pv, dict) else None
    candidates = [
        ("chrome", policy_source.get("chrome")),
        ("chromePolicies", policy_source.get("chromePolicies")),
        ("policyValues.chrome.policies", (pv_chrome or {}).get("policies") if isinstance(pv_chrome, dict) else None),
        ("policyValues.chrome", pv_chrome),
        ("<root>", policy_source),
    ]
    for label, d in candidates:
        if not isinstance(d, dict):
            continue
        sub = d.get("policies")
        if isinstance(sub, dict):
            yield label + ".policies", sub
        yield label, d


def find_policy(policy_source, key):
    """Return (value, container_label) for key, or (None, None) if it is nowhere."""
    for label, d in _policy_containers(policy_source):
        if key in d:
            return _value_of(d[key]), label
    return None, None


def device_affiliation_ids_from_devicesettings():
    try:
        for p in PROTO_PATHS:
            if p not in sys.path:
                sys.path.insert(0, p)
        import device_management_backend_pb2 as dm
        files = [f for f in glob.glob(os.path.join(DEVICESETTINGS_DIR, "policy.*"))
                 if f.rsplit(".", 1)[-1].isdigit()]
        if not files:
            return []
        path = max(files, key=lambda f: int(f.rsplit(".", 1)[-1]))
        resp = dm.PolicyFetchResponse()
        resp.ParseFromString(open(path, "rb").read())
        pd = dm.PolicyData()
        pd.ParseFromString(resp.policy_data)
        return list(pd.device_affiliation_ids)
    except Exception as e:
        print(f"note: could not read device affiliation ids ({e})", file=sys.stderr)
        return []

PRINTER_EXTERNAL_POLICIES = ["PrintersBulkConfiguration", "DevicePrinters"]

def _external_ref(value):
    if isinstance(value, str):
        try:
            value = json.loads(value)
        except ValueError:
            return None, None
    if isinstance(value, dict):
        return value.get("url"), value.get("hash")
    return None, None


def _to_inline_printer(rec):
    if not isinstance(rec, dict):
        return None
    if not (rec.get("display_name") and rec.get("uri")):
        return None
    return rec


def inline_bulk_printers(policy_source, timeout=20):
    seen, out = set(), []
    for name in PRINTER_EXTERNAL_POLICIES:
        value, _ = find_policy(policy_source, name)
        if value is None:
            continue
        url, want = _external_ref(value)
        if not url:
            continue
        try:
            with urllib.request.urlopen(url, timeout=timeout) as r:
                data = r.read()
            if want:
                got = hashlib.sha256(data).hexdigest()
                if got.lower() != str(want).lower():
                    raise ValueError(f"sha256 mismatch (got {got}, expected {want})")
            records = json.loads(data.decode("utf-8"))
            if not isinstance(records, list):
                raise ValueError("printer data is not a list")
        except Exception as e:
            print(f"note: could not inline {name} from {url} ({e})", file=sys.stderr)
            continue
        for rec in records:
            p = _to_inline_printer(rec)
            if not p:
                continue
            key = (p["display_name"], p["uri"])
            if key not in seen:
                seen.add(key)
                out.append(p)
    return out


def _norm(k):
    return "".join(c for c in k.lower() if c.isalnum())


def deep_find_string(policy_source, names):
    hits = []

    def walk(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if isinstance(v, str) and v and _norm(k) in names:
                    hits.append(v)
                walk(v)
        elif isinstance(o, list):
            for i in o:
                walk(i)

    walk(policy_source)
    return hits[0] if hits else None


def build_ext_settings(forcelist, install_ublock, force_exts):
    ext_settings = {}
    for entry in forcelist:
        if ";" in entry:
            ext_id, update_url = entry.split(";", 1)
        else:
            ext_id = entry
            update_url = "https://clients2.google.com/service/update2/crx"
        entry_dict = ext_settings.get(ext_id, {})
        if ext_id in force_exts:
            entry_dict["installation_mode"] = "force_installed"
        else:
            entry_dict["installation_mode"] = "normal_installed"
        entry_dict["update_url"] = update_url
        ext_settings[ext_id] = entry_dict

    if install_ublock:
        ext_settings["blockddmmcjpfkbhanlgegpmjpfpfjka"] = {
            "installation_mode": "normal_installed",
            "update_url": "https://ublock.r58playz.dev/update.xml",
        }

    return ext_settings

def ext_list(s):
    if not s or not str(s).strip():
        return []
    return [i.strip() for i in str(s).split(",") if i.strip()]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--extracted", required=True, help="Path to extracted.json")
    parser.add_argument("--policy-source", required=True, help="Path to original policy.json (for passthrough fields)")
    parser.add_argument("--email", required=True, help="Target user email")
    parser.add_argument("--ublock", action="store_true", help="Install uBlock Origin")
    parser.add_argument("--force-install-exts", type=ext_list, nargs="?", const="", default=[], help="IDs to keep on force install separated by commas")
    parser.add_argument("--output", required=True, help="Output policies.json path")
    parser.add_argument("--affiliation-id", default=None,
                        help="Override the affiliation id written to user_affiliation_ids. By default "
                             "it is read from the live device policy so the user is affiliated to the "
                             "same id the real enrollment uses (what force-installed monitors like "
                             "Securly need to read device attributes); falls back to 'modmium' if the "
                             "device policy has none.")
    parser.add_argument("--no-affiliation", action="store_true",
                        help="Do not write affiliation ids (leaves the user unaffiliated)")
    parser.add_argument("--directory-api-id", default=None,
                        help="Directory device id to report (getDirectoryDeviceId). Defaults to the "
                             "one found in the dump's status section, so the device keeps the identity "
                             "it had when really enrolled. A monitor only matches a device its backend "
                             "already knows, so this must equal the device's real id in the org.")
    args = parser.parse_args()

    with open(args.extracted, "r", encoding="utf-8") as f:
        extracted = json.load(f)

    with open(args.policy_source, "r", encoding="utf-8") as f:
        policy_source = json.load(f)

    user = dict(DEFAULTS)

    found, missing = [], []
    for key in PASSTHROUGH_POLICIES:
        val, label = find_policy(policy_source, key)
        if val is not None:
            user[key] = val
            found.append(f"{key} (from {label})")
        else:
            missing.append(key)
    print("passthrough found:   " + (", ".join(found) if found else "(none)"), file=sys.stderr)
    print("passthrough missing: " + (", ".join(missing) if missing else "(none)"), file=sys.stderr)
    if not found:
        containers = [label for label, _ in _policy_containers(policy_source)]
        print("WARNING: no passthrough policies matched. Top-level keys in policy.json: "
              + ", ".join(sorted(policy_source.keys()) if isinstance(policy_source, dict) else ["<not an object>"]),
              file=sys.stderr)
        print("         containers searched: " + ", ".join(containers), file=sys.stderr)

    printers = inline_bulk_printers(policy_source)
    if printers:
        user["Printers"] = printers
        user.setdefault("UserPrintersAllowed", True)
        print(f"printers: inlined {len(printers)} printer(s) into Printers "
              + "(" + ", ".join(p["display_name"] for p in printers) + ")", file=sys.stderr)
    else:
        print("printers: none inlined (no external bulk printer policy, or fetch failed)", file=sys.stderr)

    forcelist = extracted.get("user", {}).get("ExtensionInstallForcelist", [])
    if isinstance(forcelist, list) and forcelist:
        user["ExtensionInstallForcelist"] = forcelist

    if args.ublock:
        existing = user.get("ExtensionInstallForcelist", [])
        ublock_entry = "blockddmmcjpfkbhanlgegpmjpfpfjka;https://ublock.r58playz.dev/update.xml"
        if ublock_entry not in existing:
            existing.append(ublock_entry)
        user["ExtensionInstallForcelist"] = existing

    user["ExtensionSettings"] = build_ext_settings(
        user.get("ExtensionInstallForcelist", []),
        args.ublock,
        args.force_install_exts,
    )

    # force-install the launcher PWA, merged with any WebAppInstallForceList the org already pushes
    web_apps = user.get("WebAppInstallForceList", [])
    if isinstance(web_apps, str): # some exports stringify list policies; parse back to a list
        try:
            web_apps = json.loads(web_apps)
        except ValueError:
            web_apps = []
    if not isinstance(web_apps, list):
        web_apps = []
    if not any(isinstance(a, dict) and a.get("url") == LAUNCHER_WEB_APP["url"] for a in web_apps):
        web_apps.append(dict(LAUNCHER_WEB_APP))
    user["WebAppInstallForceList"] = web_apps
    print(f"web apps: force-installing the launcher ({LAUNCHER_WEB_APP['url']})", file=sys.stderr)

    result = {
        "policy_user": args.email,
        "managed_users": ["*"],
        "use_universal_signing_keys": True,
        "user": user,
        "extensions": extracted.get("extensions", {}),
        "device": {},
    }

    if not args.no_affiliation:
        if args.affiliation_id:
            affiliation_ids = [args.affiliation_id]
            source = "from --affiliation-id"
        else:
            affiliation_ids = device_affiliation_ids_from_devicesettings()
            source = "from device policy"
            if not affiliation_ids:
                affiliation_ids = ["modmium"]
                source = "fallback (device policy had none)"
        result["user_affiliation_ids"] = affiliation_ids
        result["device_affiliation_ids"] = affiliation_ids
        result["allow_set_device_attributes"] = True
        print(f"affiliation: user_affiliation_ids = {affiliation_ids} ({source})", file=sys.stderr)

    directory_api_id = args.directory_api_id or deep_find_string(policy_source, {"directoryapiid"})
    if directory_api_id:
        result["directory_api_id"] = directory_api_id
        print(f"directory_api_id: {directory_api_id}"
              + ("" if args.directory_api_id else " (recovered from dump)"), file=sys.stderr)
    else:
        print("directory_api_id: none (not in dump; pass --directory-api-id if a monitor needs it)",
              file=sys.stderr)

    with open(args.output, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)

    print(f"policies.json written to {args.output}")

if __name__ == "__main__":
    main()
