-- Reference dumps from MAME for comparing the port (pixel- and memory-exact):
--   WR_OUT=dir  WR_SHOTS="3040,3200"  WR_LAST=3210
--   WR_PRESS="Coin 1@1000+6,1 Player Start@1100+6,P1 Button 1@1300+2300,P1 Left@2950+40"
--   mame wrally -rompath roms -video none -sound none -nothrottle -seconds_to_run 120 \
--        -nvram_directory <tmp> -cfg_directory <tmp> -skip_gameinfo -autoboot_script tools/mame_dump.lua
-- writes per frame: m<F>.png (screen), vram/vregs/ram/pal/spr<F>.bin (big-endian words).
-- The same inputs in wrally.exe:  --press coin1@1000+6 --press start1@1100+6 --press b1@1300+2300 ...
-- MAME's frame F corresponds to wrally.exe's shot F (one frame later in movement).
-- Draw a MAME state with the port's renderer:
--   WRALLY_RENDER=vram.bin,vregs.bin,pal.bin,out.png,spr.bin wrally.exe --headless roms/wrally.zip
local out = os.getenv("WR_OUT")
local shots = {}
for f in string.gmatch(os.getenv("WR_SHOTS") or "", "%d+") do shots[tonumber(f)] = true end
local last = tonumber(os.getenv("WR_LAST") or "3100")
local press = {}  -- {field name, start, len}
for name, s, l in string.gmatch(os.getenv("WR_PRESS") or "", "([^@,]+)@(%d+)%+(%d+)") do press[#press+1] = {name, tonumber(s), tonumber(l)} end
local m = manager.machine
local cpu = m.devices[":maincpu"]
local mem = cpu.spaces["program"]
local scr = m.screens[":screen"]
local fields = {}
for _, port in pairs(m.ioport.ports) do for fname, field in pairs(port.fields) do fields[fname] = field end end
local function dump(file, a, n)
  local f = io.open(file, "wb")
  for i = 0, n - 1, 2 do local w = mem:read_u16(a + i); f:write(string.char((w >> 8) & 0xff, w & 0xff)) end
  f:close()
end
emu.register_frame_done(function()
  local fr = scr:frame_number()
  for _, p in ipairs(press) do
    local fld = fields[p[1]]
    if fld then fld:set_value((fr >= p[2] and fr < p[2] + p[3]) and 1 or 0) end
  end
  if shots[fr] then
    scr:snapshot(out .. "/m" .. fr .. ".png")
    dump(out .. "/vram" .. fr .. ".bin", 0x100000, 0x4000)
    dump(out .. "/vregs" .. fr .. ".bin", 0x108000, 8)
    dump(out .. "/ram" .. fr .. ".bin", 0xfec000, 0x4000)
    dump(out .. "/pal" .. fr .. ".bin", 0x200000, 0x4000)
    dump(out .. "/spr" .. fr .. ".bin", 0x440000, 0x1000)
  end
  if fr >= last then m:exit() end
end)

