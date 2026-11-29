"""Provision optional GNSS service logins in the current user's OS vault."""

import argparse
from getpass import GetPassWarning, getpass
import json
import sys
import warnings


SERVICES = ("galileo-gsc", "edas", "gps")
ACCOUNT = "login"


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("set", "delete"))
    parser.add_argument("service", choices=SERVICES)
    args = parser.parse_args()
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
