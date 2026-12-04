import json  # parse the portal's dialog log line
import os  # paths, env, group kill
import shutil  # which(), rmtree()
import signal  # stop the portal group
import subprocess  # run the portal
import sys  # path, platform, exit
import tempfile  # throwaway folder

# The portal stand-in and NW.js portal dialogs are Linux-only.
if sys.platform != "linux":
    sys.exit(0)

# Without a private bus there is no way to answer the dialog.
if shutil.which("dbus-run-session") is None:
    sys.exit(0)

# Make nw_util importable.
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from nw_util import get_configured_webdriver

from selenium.webdriver.chrome.options import Options
from selenium.webdriver.common.by import By
from selenium.webdriver.support.ui import WebDriverWait
from selenium.webdriver.support import expected_conditions as EC

# The scary title Chrome used; the fix must not title the save dialog with it.
SCARY = "Warning: this site can see edits you make"

testdir = os.path.dirname(os.path.abspath(__file__))  # holds the app + portal

# A throwaway path the save dialog will "pick".
workdir = tempfile.mkdtemp(prefix="save-file-picker-title-")
target = os.path.join(workdir, "saved.txt")

# Portal on its own bus; answers the save dialog with `target`.
portal = subprocess.Popen(
    ["dbus-run-session", "--", "python3",
     os.path.join(testdir, "file_chooser_portal.py"), target],
    stdout=subprocess.PIPE,  # first the bus address, then a line per dialog
    text=True,
    preexec_fn=os.setsid,  # own group, so one kill stops it
)

try:
    bus_address = portal.stdout.readline().strip()  # printed when the portal is up
    assert bus_address, "file_chooser_portal.py did not print a bus address"
    os.environ["DBUS_SESSION_BUS_ADDRESS"] = bus_address  # chromedriver passes it to NW.js

    options = Options()
    options.add_argument("nwapp=" + testdir)  # run this app
    # Headed: headless NW.js cancels file dialogs.
    driver = get_configured_webdriver(chrome_options_instance=options)
    try:
        driver.find_element(By.ID, "save").click()  # open the save picker
        # The save completes once the portal answers, setting the file name.
        WebDriverWait(driver, 30).until(
            EC.text_to_be_present_in_element((By.ID, "saved"), "saved.txt")
        )
        assert driver.find_element(By.ID, "saved").text == "saved.txt"
    finally:
        driver.quit()

    # The portal logged the dialog it just answered; check its title.
    dialog = json.loads(portal.stdout.readline())
    assert dialog["method"] == "SaveFile", dialog  # it was the save picker
    assert dialog["title"] != SCARY, dialog  # and not the scary website warning
finally:
    os.killpg(portal.pid, signal.SIGTERM)  # stop portal + bus
    shutil.rmtree(workdir, ignore_errors=True)
