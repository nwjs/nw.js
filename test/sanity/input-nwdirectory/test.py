import os  # paths, env, group kill
import shutil  # which(), rmtree()
import signal  # SIGTERM the portal group
import subprocess  # run the portal
import sys  # path, platform, exit
import tempfile  # throwaway folder

# Portal stand-in and NW.js portal dialogs are Linux-only.
if sys.platform != "linux":
    sys.exit(0)

# No private bus means no way to answer the dialog.
if shutil.which("dbus-run-session") is None:
    sys.exit(0)

# Make nw_util importable.
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from nw_util import get_configured_webdriver

from selenium.webdriver.chrome.options import Options
from selenium.webdriver.common.by import By
from selenium.webdriver.support.ui import WebDriverWait
from selenium.webdriver.support import expected_conditions as EC

testdir = os.path.dirname(os.path.abspath(__file__))  # holds the app + portal

# Temp folder the portal will "pick".
workdir = tempfile.mkdtemp(prefix="input-nwdirectory-")
picked = os.path.join(workdir, "picked")
os.mkdir(picked)
open(os.path.join(picked, "file.txt"), "w").close()  # a file inside it

# Portal on its own bus; answers the folder dialog with `picked`.
portal = subprocess.Popen(
    ["dbus-run-session", "--", "python3",
     os.path.join(testdir, "file_chooser_portal.py"), picked],
    stdout=subprocess.PIPE,  # reads the bus address
    text=True,
    preexec_fn=os.setsid,  # own group, so one kill stops it
)

try:
    bus_address = portal.stdout.readline().strip()  # printed when portal is up
    assert bus_address, "file_chooser_portal.py did not print a bus address"
    os.environ["DBUS_SESSION_BUS_ADDRESS"] = bus_address  # chromedriver passes it to NW.js

    options = Options()
    options.add_argument("nwapp=" + testdir)  # run this app
    # Headed: headless NW.js cancels file dialogs.
    driver = get_configured_webdriver(chrome_options_instance=options)
    try:
        driver.find_element(By.ID, "choose").click()  # open the picker
        # Wait for the pick; an unfixed build crashes here.
        WebDriverWait(driver, 30).until(
            EC.text_to_be_present_in_element((By.ID, "result"), "picked")
        )
        # nwdirectory returns the folder itself.
        assert driver.find_element(By.ID, "result").text == "picked"
    finally:
        driver.quit()
finally:
    os.killpg(portal.pid, signal.SIGTERM)  # stop portal + bus
    shutil.rmtree(workdir, ignore_errors=True)
