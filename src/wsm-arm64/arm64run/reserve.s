# Keeps 0x100000000-0x300000000 free for the arm64 program: its own image, arm64 dyld and the stack
# below 0x180000000, then the arm64 shared region (0x180000000, 6 GB) where dyld maps Apple's arm64e
# libraries. Without it, macOS would put arm64run's own memory (mmap, malloc) there. The segment has
# no access until arm64run or dyld maps something over it.
.zerofill __ARM64,__space,_arm64_space,0x200000000,14
