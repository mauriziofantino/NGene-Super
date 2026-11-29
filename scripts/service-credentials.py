"""Provision optional GNSS service logins in the current user's OS vault."""

import argparse
from getpass import GetPassWarning, getpass
import json
from pathlib import Path
import sys
import warnings


SERVICES = ("galileo-gsc", "edas", "gps")
ACCOUNT = "login"
GSC_HOST = "osnma.gsc-europa.eu"
GSC_PORT = 2222
GSC_TIMEOUT = 10
GSC_PRODUCTS = ("/OSNMA_PublicKey/Applicable", "/OSNMA_MerkleTree/Applicable")


class WindowsVault:
    """Use a single, machine-local generic credential per service."""

    def __init__(self):
        from win32ctypes.pywin32 import pywintypes, win32cred

        self.api = win32cred
        self.error = pywintypes.error

    def set_password(self, target, account, value):
        self.api.CredWrite({
            "Type": self.api.CRED_TYPE_GENERIC,
            "TargetName": target,
            "UserName": account,
            "CredentialBlob": value,
            "Persist": self.api.CRED_PERSIST_LOCAL_MACHINE,
        }, 0)

    def delete_password(self, target, account):
        try:
            self.api.CredDelete(target, self.api.CRED_TYPE_GENERIC, 0)
        except self.error as error:
            if error.winerror != 1168:  # ERROR_NOT_FOUND
                raise

    def get_password(self, target, account):
        try:
            item = self.api.CredRead(target, self.api.CRED_TYPE_GENERIC, 0)
        except self.error as error:
            if error.winerror == 1168:  # ERROR_NOT_FOUND
                return None
            raise
        if item["UserName"] != account:
            return None
        return item["CredentialBlob"].decode("utf-16-le").removeprefix("\ufeff")


def os_vault():
    if sys.platform == "win32":
        return WindowsVault()
    if sys.platform == "darwin":
        from keyring.backends.macOS import Keyring

        # Select the user's default keychain explicitly.
        vault = Keyring()
        vault.keychain = None
    elif sys.platform.startswith("linux"):
        from keyring.backends.SecretService import Keyring

        vault = Keyring()
    else:
        raise RuntimeError("No supported OS vault")
    return vault


def read_hidden(prompt):
    if not sys.stdin.isatty() or not sys.stderr.isatty():
        raise GetPassWarning("Interactive terminal required")
    with warnings.catch_warnings():
        warnings.simplefilter("error", GetPassWarning)
        return getpass(prompt)


def check_gsc(vault, target, known_hosts):
    """Check authenticated read access to the official SFTP directory."""
    try:
        import paramiko
    except ImportError:
        print("Install the paramiko package to check GSC SFTP.", file=sys.stderr)
        return 1

    with paramiko.SSHClient() as client:
        client.set_missing_host_key_policy(paramiko.RejectPolicy())
        try:
            client.load_host_keys(known_hosts or str(Path.home() / ".ssh" / "known_hosts"))
        except (OSError, ValueError, paramiko.SSHException):
            print("Cannot load the trusted SSH known_hosts file.", file=sys.stderr)
            return 1
        if not client.get_host_keys().lookup(f"[{GSC_HOST}]:{GSC_PORT}"):
            print("The verified GSC host key is missing from known_hosts.", file=sys.stderr)
            return 1

        stored = vault.get_password(target, ACCOUNT)
        if stored is None:
            print("Save the Galileo GSC credential first.", file=sys.stderr)
            return 1
        login = json.loads(stored)
        if not isinstance(login, dict) or any(
            not isinstance(login.get(field), str) or not login[field]
            for field in ("username", "password")
        ):
            print("The saved Galileo GSC credential is invalid.", file=sys.stderr)
            return 1
        try:
            client.connect(
                GSC_HOST, port=GSC_PORT, username=login["username"],
                password=login["password"], allow_agent=False, look_for_keys=False,
                timeout=GSC_TIMEOUT, banner_timeout=GSC_TIMEOUT,
                auth_timeout=GSC_TIMEOUT, channel_timeout=GSC_TIMEOUT,
            )
        except paramiko.BadHostKeyException:
            print("GSC host key does not match the trusted record.", file=sys.stderr)
            return 1
        except paramiko.AuthenticationException:
            print("GSC rejected the login. Check the account and OSNMA access.", file=sys.stderr)
            return 1
        except (OSError, paramiko.SSHException):
            print("Could not establish the verified GSC SSH connection.", file=sys.stderr)
            return 1
        try:
            with client.open_sftp() as sftp:
                sftp.get_channel().settimeout(GSC_TIMEOUT)
                for directory in GSC_PRODUCTS:
                    sftp.listdir(directory)
        except (OSError, paramiko.SSHException):
            print("Login accepted, but the OSNMA product directories could not be read.",
                  file=sys.stderr)
            return 1

    print("GSC SFTP login accepted. Public key and Merkle product directories are readable.")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("set", "delete", "check"))
    parser.add_argument("service", choices=SERVICES)
    parser.add_argument("--known-hosts", metavar="FILE", help="Trusted SSH host keys for check")
    args = parser.parse_args()
    if args.action == "check" and args.service != "galileo-gsc":
        parser.error("check is available for galileo-gsc")
    if args.known_hosts and args.action != "check":
        parser.error("--known-hosts is only used by check")
    target = "nav-ngene-evo:" + args.service
    try:
        vault = os_vault()
    except ImportError:
        print("Install the keyring package for this Python interpreter.", file=sys.stderr)
        return 1
    except Exception:
        print("The operating-system vault is unavailable.", file=sys.stderr)
        return 1

    try:
        if args.action == "check":
            return check_gsc(vault, target, args.known_hosts)
        if args.action == "set":
            username = read_hidden("Username: ")
            password = read_hidden("Password: ")
            if not username or not password:
                print("Username and password are required.", file=sys.stderr)
                return 1
            vault.set_password(target, ACCOUNT, json.dumps({
                "username": username,
                "password": password,
            }, ensure_ascii=False))
            print("Credential saved.")
        else:
            vault.delete_password(target, ACCOUNT)
            print("Credential removed.")
    except (GetPassWarning, EOFError, KeyboardInterrupt):
        print("Credential entry cancelled or no interactive terminal.", file=sys.stderr)
        return 1
    except Exception:
        # Backend exception messages are not suitable for logs containing secrets.
        print("Credential operation failed. Check the OS vault and its permissions.",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
