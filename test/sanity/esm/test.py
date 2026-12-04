import time
import os
import sys
import re
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from nw_util import *

from selenium import webdriver
from selenium.webdriver.chrome.options import Options
from selenium.webdriver.common import utils
from selenium.webdriver.common.by import By
test_dir = os.path.dirname(os.path.abspath(__file__))
chrome_options = Options()
chrome_options.add_argument('nwapp=' + test_dir)
pkgjson = '\n{\n  "name": "test-esm",\n  "main": "main.html",\n  "chromium-args": "--enable-features=NWESM",\n  "node-main": "index.js"\n}\n'
with open(os.path.join(test_dir, 'package.json'), 'w') as bg:
    bg.write(pkgjson)
driver = get_configured_webdriver(chrome_options_instance=chrome_options)
driver.implicitly_wait(2)
try:
    print(driver.current_url)
    result = wait_for_element_id_content(driver, 'output', 'test object=')
    print(result)
    assert 'typeof test=object' in result
    assert 'Hello world' in result
    assert "Failed to resolve module specifier 'fs'" in result
    assert re.search('"meta-url":"file://.*?/src/content/nw/test/sanity/esm/test\\.mjs"', result)
    # PR #8401: a bare require() in the DOM now resolves from node_modules under NWESM.
    assert 'require-pkg=greetings' in wait_for_element_id_content(driver, 'output', 'require-pkg=greetings')
    driver.find_element(By.ID, 'devtools').click()
    print('wait for devtools open')
    time.sleep(3)
    wait_window_handles(driver, 2)
finally:
    driver.quit()
pkgjson = '\n{\n  "name": "test-esm",\n  "main": "main.html",\n  "chromium-args": "--enable-features=NWESM,NWChainImportNode",\n  "node-main": "index.js"\n}\n'
with open(os.path.join(test_dir, 'package.json'), 'w') as bg:
    bg.write(pkgjson)
driver = get_configured_webdriver(chrome_options_instance=chrome_options, port=0)
driver.implicitly_wait(2)
try:
    print(driver.current_url)
    result = wait_for_element_id_content(driver, 'output', 'test object=')
    print(result)
    assert 'typeof test=object' in result
    assert 'Hello world' in result
    assert 'enable-features=NWESM,NWChainImportNode' in result
    assert re.search('"meta-url":"file://.*?/src/content/nw/test/sanity/esm/test\\.mjs"', result)
    # PR #8401: require() still resolves the package, and import() now does too via Node's resolver.
    assert 'require-pkg=greetings' in wait_for_element_id_content(driver, 'output', 'require-pkg=greetings')
    assert 'import-pkg=greetings' in wait_for_element_id_content(driver, 'output', 'import-pkg=greetings')
finally:
    driver.quit()
