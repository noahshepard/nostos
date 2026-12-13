## FS TRACE 

## What happens on the way down? List the functions that run, in order, from fs_trace() down to the point where your process stops running, and say which layer each one belongs to. You do not need every helper function: aim for the calls where the work moves from one layer to the next.
-  `fs_trace` (user), userspace function that invokes svc #SYS_fs_trace
- `sys_fs_trace`, the syscall handler for fs_trace
- `vfs_read`, vfs layer 
- `fat_read`, filesystem (FAT32) layer 
- `blk_file_read`, reads block, takes custom map function so it's not FAT-specific 
- `bread`/`bget`, cache layer, sit above `sd_read` and caches blocks 
- `sd_read`/`transfer`, reads physical data of SD card 
- `block`, called by `transfer`, process blocks until the physical operation is completed. 

## What blocks are used? Which blocks did the read need, which of them (if any) were already in the buffer cache, and which did the cache have to read from the SD card? For each block that it read from the SD card, what is in it, and which layer asked for it, and why? Which layer turned the block number into the sector number that sd_read() got?
- fs block 32 once, reads SD (read by `fat_get`) --> fat metadata
- fs block 2069 once, reads SD (read by `blk_file_read`/`fat_map`) --> data block 
The cache layer turned the block number into the sector number. 

## Where does waiting happen? Where does your process stop running because it blocks on the SD card doing I/O? Which process is running when the SD card’s interrupt arrives, and what happens between then and the moment your process continues?
The blocking happens during the SD card read. After it initates the read by writing to `xfer` and calling `start_sector` it blocks on `xfer`. 
Once the SD card sends the IRQ,the running process (which could be any unblocked process, but in my case was `vtty`) handles the IRQ and wakes the corresponding process. 
From there, the calling process (`fstrace`) resumes next time it would be scheduled. 

## What happens on the way up? How do the 100 bytes get from the SD card into fs_trace()’s buffer? Name each place where they are copied.
There is the inital read, which happens in the sd card driver. The driver copies the data from the SD data register to the block buffer. Then in `blk_file_read`, the data is copied out of the block buffer, to the original stack buffer which `fs_trace` declared. 

## What purpose does each layer serve? For each layer, name something that it knows that the layers above it do not. (Which layer knows about file paths? About sectors? About the size of the file?)
- SD Card Driver: this handles the physical layer of the read. It knows the location of a given physical sectors on the SD card. 
- Cache Layer: it knows which fs blocks are in memory/on disk. It also handles translation between fs blocks and SD sectors. 
- File System Layer: this handles the organization of files/directories and how their metadata is stored. Deals in units of blocks. 
- VFS Layer: handles the abstraction of file system operations (read, write, create, mount) using vnodes, without understanding of internal filesystem metadata/implementation
- Syscall Layer: ABI exposed to the user, uses operatons like read/write on abstract file descriptors. 

## What happens if you do it again? Run fstrace a second time. What is different, and why?
Because the data was put into `bread`'s cache after the first run, the SD card driver is never invoked, and the data is alread stored in memory. 


## Cache Performance 
### With Cache 
Read 168 sectors, wrote 1150, in 1290 transfers 
### Without Cache
Read 5942 sectors and wrote 1150, in 7064 transfers
### Analysis 
Without a cache there are certain blocks that the filesystem reads from many times (likely metadata or directory blocks), whereas it only reads the actual data blocks once. 
