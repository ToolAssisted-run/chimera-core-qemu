-- run-frontend.sh's script for Chimera's window: run the project's machine a
-- number of frames with nothing pressed, write the first MiB of System RAM
-- and the bindings the window has (chimera.controls.effective(): with none
-- changed by a person, the package's own). Based on the DOSBox-X core's
-- frontend-ram.lua and dump-controls.lua.
-- The job file named by CHIMERA_QEMU_JOB says:
--   frames=<n>  out=<RAM file>  meta=<status file>  binds=<bindings, JSON>
local function writeAll(path, data)
	local f = assert(io.open(path, "wb"))
	f:write(data)
	f:close()
end

local job = {}
local function finish(status, detail)
	if job.meta then
		writeAll(job.meta, "status=" .. status .. "\ndetail=" .. (detail or "") .. "\n")
	end
	client.exit()
end

local function main()
	local jobPath = os.getenv("CHIMERA_QEMU_JOB")
	if jobPath == nil then error("CHIMERA_QEMU_JOB is not set") end
	for line in io.lines(jobPath) do
		local k, v = line:match("^([^=]+)=(.*)$")
		if k then job[k] = v end
	end
	if emu.getcorename() ~= "QEMU" then
		finish("ERROR", "wrong core: " .. tostring(emu.getcorename()))
		return
	end
	pcall(function() client.speedmode(6400) end)
	pcall(function() client.invisibleemulation(true) end)
	for _ = 1, tonumber(job.frames) or 240 do
		emu.frameadvance()
	end
	local ram = memory.read_bytes_as_array(0, 1048576, "System RAM")
	local chunks = {}
	for i = 1, #ram do chunks[i] = string.char(ram[i]) end
	writeAll(job.out, table.concat(chunks))
	writeAll(job.binds, chimera.controls.effective())
	finish("OK", "")
end

local ok, err = xpcall(main, debug.traceback)
if not ok then finish("ERROR", (tostring(err):gsub("%s+", " "))) end
