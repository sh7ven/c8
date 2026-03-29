#define _POSIX_C_SOURCE 199309L
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>

#define die(msg) { perror(msg); exit(1); }
#define INSN_OFFSET 0x200
#define RES 16

static const uint8_t font[80] = {
  0xF0, 0x90, 0x90, 0x90, 0xF0, 0x20, 0x60, 0x20, 0x20, 0x70,
  0xF0, 0x10, 0xF0, 0x80, 0xF0, 0xF0, 0x10, 0xF0, 0x10, 0xF0,
  0x90, 0x90, 0xF0, 0x10, 0x10, 0xF0, 0x80, 0xF0, 0x10, 0xF0,
  0xF0, 0x80, 0xF0, 0x90, 0xF0, 0xF0, 0x10, 0x20, 0x40, 0x40

},                   key_value[256] = {
  ['1']=1, ['2']=2, ['3']=3, ['4']=0xC, ['q']=4,   ['w']=5, ['e']=6,  ['r']=0xD,
  ['a']=7, ['s']=8, ['d']=9, ['f']=0xE, ['z']=0xA, ['x']=0, ['c']=0xB,['v']=0xF
};

static struct {
  uint8_t mem[4096], v[16], disp[32][64], keys[16], sp, delay, sound;
  uint16_t i, pc, stack[16];
  bool dirty;
} cpu;

static struct { 
  uint32_t *buf; 
  int w, h, pitch;
} fb;

static struct termios term_saved;

static uint64_t boot_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);

  return (uint64_t) t.tv_sec * 1000000000ull + t.tv_nsec;
}

static void wait_until(uint64_t deadline) {
  int64_t left = deadline - boot_ns();

  if (left > 0) {
    struct timespec ts = {0, left};
    nanosleep(&ts, NULL);
  }
}

static void fb_open(void) {
  int fd = open("/dev/fb0", O_RDWR);
  if (fd < 0) die("open /dev/fb0");

  struct fb_var_screeninfo vi; struct fb_fix_screeninfo fi;

  if (ioctl(fd, FBIOGET_VSCREENINFO, &vi) < 0 ||
      ioctl(fd, FBIOGET_FSCREENINFO, &fi) < 0 ||
      (fb.buf = mmap(NULL, fi.line_length * vi.yres, 3, MAP_SHARED, fd, 0)) == MAP_FAILED)
    
    die("fb setup");

  fb.w = vi.xres; 
  fb.h = vi.yres; 
  fb.pitch = fi.line_length / 4;

  close(fd);
}


static void fb_blit(void) {
  int xoff = (fb.w - 64 * RES) / 2, yoff = (fb.h - 32 * RES) / 2;
  for (int ry = 0; ry < 32 * RES; ry++)
    for (int cx = 0; cx < 64 * RES; cx++)
      fb.buf[(yoff + ry) * fb.pitch + xoff + cx] = cpu.disp[ry / RES][cx / RES] ? 0xffffffff : 0xff000000;
}


static void term_restore(void) { tcsetattr(0, TCSANOW, &term_saved); }

static void term_raw(void) {
  tcgetattr(0, &term_saved); atexit(term_restore);
  struct termios raw = term_saved;

  raw.c_lflag &= ~(ECHO | ICANON);
  raw.c_cc[VMIN] = raw.c_cc[VTIME] = 0;

  tcsetattr(0, TCSANOW, &raw);
}


static void read_keys(void) {
  memset(cpu.keys, 0, sizeof(cpu.keys));
  uint8_t buf[16];
  int n = read(0, buf, 16);

  for (int i = 0; i < n; i++) {
    if (buf[i] == 27) exit(0);

    uint8_t k = key_value[buf[i]];
    if (k) cpu.keys[k] = 1;
  }
}


static uint8_t wait_key(void) {
  for (;;) {
    read_keys();
    
    for (int k = 0; k < 16; k++) 
      if (cpu.keys[k]) return k;

    struct timespec ms = {0, 1000000};
    nanosleep(&ms, NULL);
  }
}


static void exec(void) {
  uint16_t op = (cpu.mem[cpu.pc] << 8) | cpu.mem[cpu.pc + 1];
  cpu.pc += 2;

  uint16_t nnn = op & 0xfff;

  int vx = (op >> 8) & 0xf, 
      vy = (op >> 4) & 0xf, 
      n =   op       & 0xf;

  uint8_t kk = op & 0xff, 
         *Vx = &cpu.v[vx], 
         *Vy = &cpu.v[vy], 
         *VF = &cpu.v[0xf];

  switch (op >> 12) {

    case 0:
      if      (op == 0x00e0) { memset(cpu.disp, 0, sizeof(cpu.disp)); cpu.dirty = true; }
      else if (op == 0x00ee) cpu.pc = cpu.stack[--cpu.sp];
      break;

    case 1:
      cpu.pc = nnn; 
      break;

    case 2: 
      cpu.stack[cpu.sp++] = cpu.pc; 
      cpu.pc = nnn;
      break;

    case 3: if (*Vx == kk)  cpu.pc += 2; break;
    case 4: if (*Vx != kk)  cpu.pc += 2; break;
    case 5: if (*Vx == *Vy) cpu.pc += 2; break;

    case 6: *Vx = kk; break;
    case 7: *Vx += kk; break;

    case 8:
      switch (n) {
        case 0: *Vx = *Vy; break;
        case 1: *Vx |= *Vy; break;
        case 2: *Vx &= *Vy; break;
        case 3: *Vx ^= *Vy; break;

        case 4: *VF = (*Vx + *Vy) > 255; *Vx += *Vy;      break;
        case 5: *VF = *Vx >= *Vy;        *Vx -= *Vy;      break;
        case 6: *VF = *Vx & 1;           *Vx >>= 1;       break;
        case 7: *VF = *Vy >= *Vx;        *Vx = *Vy - *Vx; break;
        case 0xe: *VF = *Vx >> 7;        *Vx <<= 1;       break;
      }
      break;

    case 9: 
      if (*Vx != *Vy) 
        cpu.pc += 2; 
      break;

    case 0xA: cpu.i = nnn; break;
    case 0xB: cpu.pc = nnn + cpu.v[0]; break;

    case 0xC: *Vx = (rand() & 0xFF) & kk; break;

    case 0xD: {
      int x = *Vx % 64, y = *Vy % 32; *VF = 0;
      for (int row = 0; row < n; row++)
        for (int bit = 0; bit < 8; bit++)
          if (cpu.mem[cpu.i + row] & (0x80 >> bit)) {
            int px = (y + row) % 32, py = (x + bit) % 64;

            if (cpu.disp[px][py]) *VF = 1;
            
            cpu.disp[px][py] ^= 1;
          }

      cpu.dirty = true;
      break;
    }

    case 0xE:
      if ((kk == 0x9E && cpu.keys[*Vx]) || (kk == 0xA1 && !cpu.keys[*Vx])) cpu.pc += 2;
      break;

    case 0xF:
      switch (kk) {
        case 7:    *Vx = cpu.delay; break;

        case 0x15: cpu.delay = *Vx; break;
        case 0x18: cpu.sound = *Vx; break;
        case 0x1E: cpu.i += *Vx; break;
        case 0x29: cpu.i = *Vx * 5; break;

        case 0x33:
            cpu.mem[cpu.i]     = *Vx / 100;
            cpu.mem[cpu.i + 1] = (*Vx / 10) % 10;
            cpu.mem[cpu.i + 2] = *Vx % 10;
            break;

        case 0x55: case 0x65:
            for (int i = 0; i <= vx; i++)
              if (kk == 0x55) cpu.mem[cpu.i + i] = cpu.v[i];
              else            cpu.v[i]           = cpu.mem[cpu.i + i];
            break;

        case 0x0A: *Vx = wait_key(); break;
      }
      break;
  }
}

int main(int argc, char *argv[]) {

  if (argc < 2) return fprintf(stderr, "usage: %s rom.ch8\n", argv[0]), 1;
  
  FILE *rom = fopen(argv[1], "rb");
  if (!rom) die(argv[1]);

  fread(cpu.mem + INSN_OFFSET, 1, sizeof(cpu.mem) - INSN_OFFSET, rom);
  fclose(rom);

  memcpy(cpu.mem, font, sizeof(font));
  cpu.pc = INSN_OFFSET;
  srand(time(NULL));

  fb_open();
  term_raw();

  uint64_t next_cpu = boot_ns(), next_timer = boot_ns(), now;

  for (;;) {
    now = boot_ns();

    if (now >= next_cpu) {
      read_keys();
      exec();

      if (cpu.dirty) cpu.dirty = (fb_blit(), false);

      next_cpu += 2000000;  // 500Hz
    }
    if (now >= next_timer) {
      if (cpu.delay) cpu.delay--;
      if (cpu.sound) cpu.sound--;

      next_timer += 16667;  // 60Hz
    }
    wait_until(next_cpu < next_timer ? next_cpu : next_timer);
  }
}
