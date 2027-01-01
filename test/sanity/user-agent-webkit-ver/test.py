import os
import sys
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from nw_util import get_configured_webdriver
from selenium.webdriver.chrome.options import Options
from selenium.webdriver.common.by import By

chrome_options = Options()
chrome_options.add_argument('nwapp=' + os.path.dirname(os.path.abspath(__file__)))
driver = get_configured_webdriver(chrome_options_instance=chrome_options, base_service_args=['--verbose'], log_file_path='log')
driver.implicitly_wait(5)
try:
    user_agent = driver.find_element(By.ID, 'result-user-agent').get_attribute('innerHTML')
    print('user agent: ' + user_agent)
    assert user_agent == '537.36 (KHTML, like Gecko)'
finally:
    driver.quit()
