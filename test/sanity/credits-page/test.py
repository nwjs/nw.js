import os   # build the path to this test's app
import sys   # extend the import path to reach nw_util
from selenium.webdriver.chrome.options import Options  # pass the app to nw

# nw_util lives one directory above each sanity test.
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from nw_util import get_configured_webdriver, wait_window_handles  # launch and wait helpers

# Chromium's placeholder text, shown when the credits were never generated.
SAMPLE = "This is sample credits page"

# Point nw at this directory's app so it opens a window to drive.
options = Options()
options.add_argument("nwapp=" + os.path.dirname(os.path.abspath(__file__)))

# Start nw under chromedriver so the credits page can be inspected.
driver = get_configured_webdriver(chrome_options_instance=options)
driver.implicitly_wait(5)  # give the window a moment to appear
try:
    wait_window_handles(driver, 1)                       # wait for the app window
    driver.switch_to.window(driver.window_handles[0])    # drive that window
    driver.get("chrome://credits/")                      # the view the bug showed empty
    text = driver.execute_script("return document.body.innerText")  # what it rendered
    assert SAMPLE not in text, text    # the placeholder must be gone
    assert "V8" in text, text          # Chromium's engine must be credited
    assert "Node.js" in text, text     # Node.js must be credited (it was skipped)
    print("PASS: chrome://credits lists the real third-party credits")
finally:
    driver.quit()  # always shut nw down, pass or fail
