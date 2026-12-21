# PlatformIO extra script: gives the OTA password to the uploader (espota) so that
# `pio run -e cc1101_multi_ota -t upload` needs no exported variable.
#
# The password is read from OTA_PASSWORD in examples/CC1101_MultipleRemotes/secrets.h, the
# same value that is compiled into the firmware. The environment variable SOMFY_OTA_PASSWORD
# takes precedence: use it when the ESP still holds an older password than the file, because
# the ESP only accepts the password of its last flash.
import os
import re
import sys
from pathlib import Path

Import("env")  # noqa: F821 (provided by PlatformIO's SCons)

SECRETS = Path(env.subst("$PROJECT_DIR")) / "examples" / "CC1101_MultipleRemotes" / "secrets.h"  # noqa: F821


def read_ota_password():
    from_env = os.environ.get("SOMFY_OTA_PASSWORD")
    if from_env:
        return from_env
    if not SECRETS.is_file():
        return ""
    for line in SECRETS.read_text(encoding="utf-8").splitlines():
        match = re.match(r'\s*#\s*define\s+OTA_PASSWORD\s+"(.*)"', line)
        if match:
            return match.group(1)
    return ""


password = read_ota_password()
if not password:
    sys.stderr.write(
        "OTA upload needs a password: set OTA_PASSWORD in %s or export SOMFY_OTA_PASSWORD.\n" % SECRETS
    )
    env.Exit(1)  # noqa: F821

env.Append(UPLOAD_FLAGS=["--auth=" + password])  # noqa: F821
