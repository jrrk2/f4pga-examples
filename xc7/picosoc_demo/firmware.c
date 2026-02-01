/*
 *  PicoSoC - A simple example SoC using PicoRV32
 *
 *  Copyright (C) 2017  Claire Xenia Wolf <claire@yosyshq.com>
 *
 *  Permission to use, copy, modify, and/or distribute this software for any
 *  purpose with or without fee is hereby granted, provided that the above
 *  copyright notice and this permission notice appear in all copies.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 */

#include <stdint.h>
#include <stdbool.h>

#  define MEM_TOTAL 0x200 /* 2 KB */

// a pointer to this is a null pointer, but the compiler does not
// know that because "sram" is a linker symbol from sections.lds.
extern uint32_t sram;

#define reg_spictrl (*(volatile uint32_t*)0x02000000)
#define reg_uart_clkdiv (*(volatile uint32_t*)0x02000004)
#define reg_uart_data (*(volatile uint32_t*)0x02000008)
#define reg_leds (*(volatile uint32_t*)0x03000000)

// --------------------------------------------------------
// External variables from minimal.c (network stack)
// --------------------------------------------------------

extern uint32_t tftp_server_ip;  // TFTP server IP configuration

// --------------------------------------------------------

void putchar(char c)
{
	if (c == '\n')
		putchar('\r');
	reg_uart_data = c;
}

void print(const char *p)
{
	while (*p)
		putchar(*(p++));
}

void print_hex(uint32_t v, int digits)
{
	for (int i = 7; i >= 0; i--) {
		char c = "0123456789abcdef"[(v >> (4*i)) & 15];
		if (c == '0' && i >= digits) continue;
		putchar(c);
		digits = i;
	}
}

void print_dec(uint32_t v)
{
	if (v >= 1000) {
		print(">=1000");
		return;
	}

	if      (v >= 900) { putchar('9'); v -= 900; }
	else if (v >= 800) { putchar('8'); v -= 800; }
	else if (v >= 700) { putchar('7'); v -= 700; }
	else if (v >= 600) { putchar('6'); v -= 600; }
	else if (v >= 500) { putchar('5'); v -= 500; }
	else if (v >= 400) { putchar('4'); v -= 400; }
	else if (v >= 300) { putchar('3'); v -= 300; }
	else if (v >= 200) { putchar('2'); v -= 200; }
	else if (v >= 100) { putchar('1'); v -= 100; }

	if      (v >= 90) { putchar('9'); v -= 90; }
	else if (v >= 80) { putchar('8'); v -= 80; }
	else if (v >= 70) { putchar('7'); v -= 70; }
	else if (v >= 60) { putchar('6'); v -= 60; }
	else if (v >= 50) { putchar('5'); v -= 50; }
	else if (v >= 40) { putchar('4'); v -= 40; }
	else if (v >= 30) { putchar('3'); v -= 30; }
	else if (v >= 20) { putchar('2'); v -= 20; }
	else if (v >= 10) { putchar('1'); v -= 10; }

	if      (v >= 9) { putchar('9'); v -= 9; }
	else if (v >= 8) { putchar('8'); v -= 8; }
	else if (v >= 7) { putchar('7'); v -= 7; }
	else if (v >= 6) { putchar('6'); v -= 6; }
	else if (v >= 5) { putchar('5'); v -= 5; }
	else if (v >= 4) { putchar('4'); v -= 4; }
	else if (v >= 3) { putchar('3'); v -= 3; }
	else if (v >= 2) { putchar('2'); v -= 2; }
	else if (v >= 1) { putchar('1'); v -= 1; }
	else putchar('0');
}

char getchar_prompt(char *prompt)
{
	int32_t c = -1;

	uint32_t cycles_begin, cycles_now, cycles;
	__asm__ volatile ("rdcycle %0" : "=r"(cycles_begin));

	reg_leds = ~0;

	if (prompt)
		print(prompt);

	while (c == -1) {
		__asm__ volatile ("rdcycle %0" : "=r"(cycles_now));
		cycles = cycles_now - cycles_begin;
		if (cycles > 12000000) {
			if (prompt)
				print(prompt);
			cycles_begin = cycles_now;
			reg_leds = ~reg_leds;
		}
		c = reg_uart_data;
	}

	reg_leds = 0;
	return c;
}

char getchar()
{
	return getchar_prompt(0);
}

uint32_t xorshift32(uint32_t *state)
{
	/* Algorithm "xor" from p. 4 of Marsaglia, "Xorshift RNGs" */
	uint32_t x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;

	return x;
}

// --------------------------------------------------------

uint32_t cmd_benchmark(bool verbose, uint32_t *instns_p)
{
	uint8_t data[256];
	uint32_t *words = (void*)data;

	uint32_t x32 = 314159265;

	uint32_t cycles_begin, cycles_end;
	uint32_t instns_begin, instns_end;
	__asm__ volatile ("rdcycle %0" : "=r"(cycles_begin));
	__asm__ volatile ("rdinstret %0" : "=r"(instns_begin));

	for (int i = 0; i < 20; i++)
	{
		for (int k = 0; k < 256; k++)
		{
			x32 ^= x32 << 13;
			x32 ^= x32 >> 17;
			x32 ^= x32 << 5;
			data[k] = x32;
		}

		for (int k = 0, p = 0; k < 256; k++)
		{
			if (data[k])
				data[p++] = k;
		}

		for (int k = 0; k < 64; k++)
		{
			x32 = x32 ^ words[k];
		}
	}

	__asm__ volatile ("rdcycle %0" : "=r"(cycles_end));
	__asm__ volatile ("rdinstret %0" : "=r"(instns_end));

	if (verbose)
	{
		print("Cycles: 0x");
		print_hex(cycles_end - cycles_begin, 8);
		putchar('\n');

		print("Instns: 0x");
		print_hex(instns_end - instns_begin, 8);
		putchar('\n');

		print("Chksum: 0x");
		print_hex(x32, 8);
		putchar('\n');
	}

	if (instns_p)
		*instns_p = instns_end - instns_begin;

	return cycles_end - cycles_begin;
}

// --------------------------------------------------------

#define XMODEM_BASE 0x00000000
#define SOH 0x01
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

static int uart_getc(void)
{
  return getchar();
}

static void uart_putc(int c)
{
  putchar(c);
}

// --------------------------------------------------------

void cmd_echo()
{
	print("Return to menu by sending '!'\n\n");
	char c;
	while ((c = getchar()) != '!')
		putchar(c);
}

// --------------------------------------------------------

static inline uint32_t peek32(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

static inline void poke32(uint32_t addr, uint32_t value)
{
    *(volatile uint32_t *)addr = value;
}

int32_t validhex(char c)
{
  int32_t v;
  if (c >= '0' && c <= '9') v = c - '0';
  else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
  else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
  else v = -1;
  return v;
}

uint32_t hex32(const char *s)
{
    uint32_t v = 0;
    int32_t ok = 0;
    do {
        char c = *s++;
	ok = validhex(c);
	if (ok >= 0)
	  {
	    v <<= 4;
	    v |= ok;
	  }
    }
    while (ok >= 0);
    return v;
}

void monitor(void)
{
    char line[64];

    print("\nROM monitor\n");

    for (;;) {
        putchar('>');
	unsigned len = 0;
	do {
	  line[len++] = getchar();
	  if (line[len-1] >= ' ') putchar(line[len-1]);
	}
	while (len < sizeof(line) && line[len-1] >= ' ');
	line[len-1] = 0;
	putchar('\n');
	print(line);
	putchar('\n');

        if (line[0] == 'R') {
            uint32_t addr = hex32(line + 2);
            uint32_t v = peek32(addr);
            print_hex(addr, 8);
            print(" = ");
            print_hex(v, 8);
            print("\n");
        }
        else if (line[0] == 'W') {
            char *p = line + 2;
            while (*p && *p != ' ') p++;
            *p++ = 0;
            uint32_t addr = hex32(line + 2);
            uint32_t val  = hex32(p);
            poke32(addr, val);
            print("OK\n");
        }
        else if (line[0] == 'G') {
            uint32_t addr = hex32(line + 2);
            print("JUMP\n");
            ((void (*)(void))addr)();
        }
        else {
            print("?\n");
        }
    }
}

// --------------------------------------------------------
// Network Boot Functions
// --------------------------------------------------------

uint32_t read_ip_address(void)
{
    char line[20];
    uint32_t octets[4];

    print("Enter TFTP server IP (e.g. 192.168.1.169): ");

    // Read IP address string
    unsigned len = 0;
    do {
        line[len] = getchar();
        if (line[len] >= ' ' && len < sizeof(line) - 1) {
            putchar(line[len]);
            len++;
        }
    } while (line[len-1] >= ' ');
    line[len] = 0;
    putchar('\n');

    // Parse octets
    const char *p = line;
    for (int i = 0; i < 4; i++) {
        octets[i] = 0;
        while (*p >= '0' && *p <= '9') {
            octets[i] = octets[i] * 10 + (*p - '0');
            p++;
        }
        if (octets[i] > 255) {
            print("Invalid octet: ");
            print_dec(octets[i]);
            print("\n");
            return 0;
        }
        if (i < 3 && *p != '.') {
            print("Invalid format (expected '.')\n");
            return 0;
        }
        if (*p) p++;  // Skip '.'
    }

    // Confirm
    print("TFTP Server: ");
    print_dec(octets[0]); putchar('.');
    print_dec(octets[1]); putchar('.');
    print_dec(octets[2]); putchar('.');
    print_dec(octets[3]); putchar('\n');

    // Pack into uint32_t (big-endian network order)
    return (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) | octets[3];
}

void main_eth();

void cmd_network_boot(void)
{
    print("\n");
    print("=== Network Boot (TFTP) ===\n");
    print("\n");

    // Get TFTP server IP
    tftp_server_ip = read_ip_address();

    if (tftp_server_ip == 0) {
        print("Invalid IP address. Using default (192.168.1.169)\n");
        tftp_server_ip = (192 << 24) | (168 << 16) | (1 << 8) | 169;
    }

    print("\nStarting network boot...\n");
    print("Device will:\n");
    print("  1. Initialize Ethernet\n");
    print("  2. Get IP via DHCP\n");
    print("  3. Download code via TFTP\n");
    print("  4. Execute from RAM\n");
    print("\n");

    // Call the main network stack
    main_eth();
}

// --------------------------------------------------------


void main()
{
	reg_leds = 31;
	reg_uart_clkdiv = 104;
	print("Booting..\n");

	reg_leds = 63;

	reg_leds = 127;
	while (getchar_prompt("Press ENTER to continue..\n") != '\r') { /* wait */ }

	print("\n");
	print("  ____  _          ____         ____\n");
	print(" |  _ \\(_) ___ ___/ ___|  ___  / ___|\n");
	print(" | |_) | |/ __/ _ \\___ \\ / _ \\| |\n");
	print(" |  __/| | (_| (_) |__) | (_) | |___\n");
	print(" |_|   |_|\\___\\___/____/ \\___/ \\____|\n");
	print("\n");

	print("Total memory: ");
	print_dec(MEM_TOTAL / 1024);
	print(" KiB\n");
	print("\n");

	print("\n");

	print("\n");

	while (1)
	{
		print("\n");

		print("Select an action:\n");
		print("\n");
		print("   [9] Run simplistic benchmark\n");
		print("   [0] Benchmark all configs\n");
		print("   [m] Run Monitor\n");
		print("   [N] Network Boot (TFTP)\n");
		print("   [e] Echo UART\n");
		print("\n");

		for (int rep = 10; rep > 0; rep--)
		{
			print("Command> ");
			char cmd = getchar();
			if (cmd > 32 && cmd < 127)
				putchar(cmd);
			print("\n");

			switch (cmd)
			{
			case '9':
				cmd_benchmark(true, 0);
				break;
			case 'm':
			        monitor();
				break;
			case 'N':
			case 'n':
				cmd_network_boot();
				break;
			case 'e':
				cmd_echo();
				break;
			default:
				continue;
			}

			break;
		}
	}
}
