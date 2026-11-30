from osv.modules import api

api.require('httpserver-html5-gui')

# httpserver-html5-gui installs /etc/httpserver.conf, which maps the GUI
# (/dashboard, /api-gui) and the API docs.  Without --config-file the server
# looks for /tmp/httpserver.conf and only the REST API is served.
_exe = '/libhttpserver-api.so --config-file=/etc/httpserver.conf'

fg = api.run(_exe)

# httpserver will run regardless of an explicit command line
# passed with "run.py -e".
daemon = api.run_on_init(_exe + ' &!')
default = daemon
