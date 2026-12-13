## Inital Performance 
- The box moves very slowly taking several seconds. Additionally, the clock takes roughly 3 seconds to update.
- On initialization, it takes over 30 seconds for all the windows to finish their initial rendering 
- Text input is extremely slow, with noticable lag for each keystroke. 
- The entire screen is being copied every frame for a total of height * width * byte_depth or 640 * 480 * 4 = 1,228,800 bytes. 
- However, only `pong` wants to be updated every frame, and `clock` only wants to be updated 1/sec. `term` and `basic` want to be updated only when actively completing a command or executing code, which depends on user input. 
- These observations were backed up by my data, it averaged only 1 frame per second, but every window either being flipped or redrawn from canvas (a copy either way). The exception to this was pong, with a pong frame tacking roughly 2s to be ready. Therefore an average of 1,075,200 bytes/frame or 3.5 windows/frame. 

## Final Performance 
- All processes feel much more responsive, with clock updating every second, and pong moving much more smoothly. 
- Since only processes that change their canvases are updated every frame, now it is much closer to the aver 312,320 bytes/frame. 
- However, the lag is more noticable and `pong`/`clock` when running `basic` or `term` consistently, which makes sense, as not only do those processes do more computation, so more processor time must be spent updating them, but if characters are being input at a fast enough rate, their entire canvas must be redrawn every couple of frames. 
- Testing with debug metrics supported these observations, the pi ran at an improved 17-20 fps, with that dropping to about 12 when running actively drawing `term` or `basic`. 
- `pong` was drawn about 5 times per second, while `clock` was drawn about 1, with the others only being drawn when active, resulting an an average 0.35 windows/frame or 26325 bytes/frame being copied.

## Video Link 
 https://drive.google.com/file/d/1PJljmPVEYhrJNNyiuNoyvV5kJedbKBTO/view
