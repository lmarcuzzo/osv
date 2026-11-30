import os
from osv.modules.api import *
from osv.modules.filemap import FileMap
from osv.modules import api

# REST control of Click (/click_plugin/*) as an httpserver-api plugin.
_module = '${OSV_BASE}/modules/httpserver-click_plugin'

usr_files = FileMap()
usr_files.add(os.path.join(_module, 'click_plugin.so')).to('/usr/mgmt/plugins/click_plugin.so')
usr_files.add(os.path.join(_module, 'api-doc/listings/click_plugin.json')).to('/usr/mgmt/api/listings/click_plugin.json')
usr_files.add(os.path.join(_module, 'func.click')).to('/func.click')

api.require('click')
api.require('httpserver-api')
