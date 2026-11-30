-- click: control the Click Modular Router from the OSv console.
-- Uses the click_plugin REST API (/click_plugin/*) and OSv's file API, so it
-- does exactly what the web dashboard does.

local cmd = {}

local CONFS = "/click_confs/"

cmd.desc = [[control the Click Modular Router]]
cmd.help = [[Usage: click [COMMAND] [ARG]

Commands:
  status          show whether Click is running and the loaded function (default)
  start           start Click with /func.click
  stop            stop Click
  restart         stop, then start Click
  log             show Click's error output
  metrics         show CPU, disk, memory and network usage
  show            print the loaded function (/func.click)
  list            list the example functions in /click_confs
  load NAME       copy /click_confs/NAME(.click) to /func.click
                  (stop Click first; then 'click start')]]

local function call(name, method, params)
  local body, status = osv_request({"click_plugin", name}, method or "GET", params)
  osv_resp_assert(status, 200)
  return body
end

local function status()
  local running = call("running")
  io.write("Click: " .. (running and "running" or "not running") .. "\n")
  if running then
    local vnf = call("vnf_identification")
    if type(vnf) == "table" and vnf.name and vnf.name ~= "" then
      io.write("Function: " .. vnf.name .. " " .. vnf.version ..
               " (" .. vnf.provider .. ") - " .. vnf.description .. "\n")
    end
  end
end

local function list()
  local content, st = osv_request({"file", CONFS}, "GET", {op = "LISTSTATUS"})
  osv_resp_assert(st, 200, 404)
  if st == 404 then
    io.stderr:write(CONFS .. ": not found\n")
    return
  end
  for _, f in ipairs(content) do
    if f.type ~= "DIRECTORY" then
      io.write((f.pathSuffix:gsub("%.click$", "")) .. "\n")
    end
  end
end

local function load(name)
  if not name then
    io.stderr:write("Usage: click load NAME\n")
    return
  end
  if not name:match("%.click$") then
    name = name .. ".click"
  end
  local content, st = osv_request({"file", CONFS .. name}, "GET", {op = "GET"}, true)
  osv_resp_assert(st, 200, 404)
  if st == 404 then
    io.stderr:write(name .. ": no such function in " .. CONFS .. "\n")
    return
  end
  call("write_file", "POST", {path = "/func.click", content = content})
  io.write("Loaded " .. name .. " into /func.click\n")
end

local actions = {
  status = status,
  start = function() io.write(tostring(call("start", "POST")) .. "\n") end,
  stop = function() io.write(tostring(call("stop", "POST")) .. "\n") end,
  restart = function()
    io.write(tostring(call("stop", "POST")) .. "\n")
    io.write(tostring(call("start", "POST")) .. "\n")
  end,
  log = function() io.write(tostring(call("log")) .. "\n") end,
  show = function() io.write(tostring(call("read_file")) .. "\n") end,
  metrics = function()
    local m = call("metrics")
    for _, v in ipairs(m.list) do
      io.write(string.format("%-14s %3d%%\n", v.name, v.value))
    end
  end,
  list = list,
  load = load,
}

cmd.main = function(args)
  local action = actions[args[1] or "status"]
  if not action then
    io.stderr:write(cmd.help .. "\n")
    return
  end
  action(args[2])
end

return cmd
