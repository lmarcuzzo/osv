from osv.modules import api

# Click Modular Router on the OSv network stack (see Makefile and
# include/osvnet.h).  The router is normally started by the
# httpserver-click_plugin REST API; this default only shows the version.
default = api.run('/click --version')
