local cpu = require('eka2l1.cpu')
local events = require('eka2l1.events')

local function growUpscaleBuffer()
    -- The 1.5x upscaler writes 645 rows (430 * 1.5) into a 360x640 RGB565 buffer, overwriting
    -- the renderer object behind it. Allocate the rows it really writes.
    cpu.setReg(0, 360 * 645 * 2)
end

events.registerBreakpointHook('spiderman_3d_s60_3rd.exe', 0x5D9A9, 0, 0x2002609D,
    growUpscaleBuffer, 0xF1CF39C9)
