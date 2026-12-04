import os        # read the harness environment and build paths
import shutil     # remove the throwaway config directory afterwards
import subprocess # run the nw binary as a child process
import sys        # detect the platform and report a skip
import tempfile   # make a throwaway config directory

# The headless-without-user-data-dir crash is on Linux and Mac; test it on Linux.
if sys.platform != "linux":
    sys.exit(0)

# The harness points CHROMEDRIVER at the driver beside the nwdist build dir.
nw = os.path.join(os.path.dirname(os.environ["CHROMEDRIVER"]), "nwdist", "nw")

# This directory is the app: nw reads its package.json and loads index.html.
app = os.path.dirname(os.path.abspath(__file__))

# A fresh config home means headless has to pick a default user data dir itself.
config_home = tempfile.mkdtemp(prefix="headless-no-user-data-dir-")

try:
    # Launch headless with no --user-data-dir, the exact case that used to crash.
    result = subprocess.run(
        [nw, app, "--headless=new", "--no-sandbox", "--enable-logging=stderr"],
        capture_output=True,  # keep stdout and stderr so we can inspect the log
        text=True,            # decode the streams as text, not bytes
        timeout=50,           # fail fast if the app hangs instead of quitting
        env={**os.environ, "XDG_CONFIG_HOME": config_home},  # steer the default dir here
    )
    # A crash exits non-zero or on a signal, so a clean 0 proves the fix holds.
    assert result.returncode == 0, result.stdout + result.stderr
    # The app's own log confirms the window loaded rather than dying on launch.
    assert "started" in (result.stdout + result.stderr), result.stdout + result.stderr
finally:
    # Drop the throwaway config dir whether the assertions passed or not.
    shutil.rmtree(config_home, ignore_errors=True)
