#!/usr/bin/env python3
"""Sign in to Google Drive with the GameSaveSync client, then register it as an rclone remote.

rclone's own login needs a localhost redirect, which "TVs and Limited Input devices" clients don't allow.
This uses the same device-code flow as the Switch app, so Mac and Switch share one client.

  gdrive_login.py [--remote gamesavesync] [--client private/google_client.json]
"""
import argparse, json, subprocess, sys, time, urllib.parse, urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCOPE = "https://www.googleapis.com/auth/drive.file"


def post(url, fields):
    data = urllib.parse.urlencode(fields).encode()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data)) as reply:
            return json.load(reply)
    except urllib.error.HTTPError as error:
        return json.load(error)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--remote", default="gamesavesync")
    parser.add_argument("--client", default=str(HERE / "private" / "google_client.json"))
    args = parser.parse_args()

    client = json.loads(Path(args.client).read_text())["installed"]
    code = post("https://oauth2.googleapis.com/device/code", {"client_id": client["client_id"], "scope": SCOPE})
    if "device_code" not in code:
        sys.exit(f"Google refused the sign-in request: {code}")

    print(f"Go to {code['verification_url']} and enter the code: {code['user_code']}", flush=True)

    deadline = time.time() + code["expires_in"]
    wait = code.get("interval", 5)
    while time.time() < deadline:
        time.sleep(wait)
        token = post("https://oauth2.googleapis.com/token", {
            "client_id": client["client_id"], "client_secret": client["client_secret"],
            "device_code": code["device_code"], "grant_type": "urn:ietf:params:oauth:grant-type:device_code"})
        if "refresh_token" in token:
            break
        if token.get("error") == "slow_down":
            wait += 5
        elif token.get("error") != "authorization_pending":
            sys.exit(f"Sign-in failed: {token.get('error')}: {token.get('error_description')}")
    else:
        sys.exit("The sign-in code expired.")

    rclone_token = json.dumps({
        "access_token": token["access_token"], "token_type": "Bearer",
        "refresh_token": token["refresh_token"],
        "expiry": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + token["expires_in"])),
    })
    subprocess.run(["rclone", "config", "delete", args.remote], capture_output=True)
    subprocess.run(["rclone", "config", "create", args.remote, "drive", f"client_id={client['client_id']}",
                    f"client_secret={client['client_secret']}", f"scope=drive.file", f"token={rclone_token}",
                    "config_is_local=false", "--non-interactive"], check=True, capture_output=True)
    print(f"Signed in. rclone remote '{args.remote}' is ready (scope drive.file).")


if __name__ == "__main__":
    main()
