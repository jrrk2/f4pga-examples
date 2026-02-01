#include <stdint.h>
#include <stddef.h>
#include "ksz8851.h"

/* =======================
 * Memory-mapped registers
 * ======================= */

#define UART    (*(volatile unsigned int *)0x02000008)
#define ETH_REG (*(volatile unsigned int *)0x04000000)

/* ETH_REG bit assignments */
#define ETH_RST   (1 << 0)
#define ETH_COPI  (1 << 1)
#define ETH_SCLK  (1 << 2)
#define ETH_CS    (1 << 3)
#define ETH_CIPO  (1 << 4)
#define ETH_INTR  (1 << 5)

/* =======================
 * Hard-coded network config
 * ======================= */

static const uint8_t MY_MAC[6]     = { 0x02,0x00,0x00,0x00,0x00,0x01 };
static const uint8_t SERVER_MAC[6] = { 0xA0,0x78,0x17,0xED,0x1D,0x3E };

// Network configuration (will be set by DHCP)
static uint32_t MY_IP      = 0x00000000UL;  /* Assigned by DHCP */
static uint32_t SERVER_IP  = 0x00000000UL;  /* Gateway from DHCP */
static uint32_t DHCP_SERVER_IP = 0x00000000UL;
static uint32_t SUBNET_MASK    = 0x00000000UL;

uint32_t tftp_server_ip;

#define MY_PORT     1234
#define SERVER_PORT 1234

/* =======================
 * DHCP State
 * ======================= */

#define DHCP_STATE_INIT       0
#define DHCP_STATE_SELECTING  1
#define DHCP_STATE_REQUESTING 2
#define DHCP_STATE_BOUND      3

static uint8_t  dhcp_state = DHCP_STATE_INIT;
static uint32_t dhcp_xid = 0x12345678;  // Transaction ID
static uint8_t link_up = 0;

/* =======================
 * TFTP State
 * ======================= */

#define TFTP_STATE_IDLE       0
#define TFTP_STATE_READING    1
#define TFTP_STATE_COMPLETE   2
#define TFTP_STATE_ERROR      3

// TFTP opcodes
#define TFTP_OP_RRQ    1  // Read request
#define TFTP_OP_WRQ    2  // Write request
#define TFTP_OP_DATA   3  // Data
#define TFTP_OP_ACK    4  // Acknowledgment
#define TFTP_OP_ERROR  5  // Error

static uint8_t  tftp_state = TFTP_STATE_IDLE;
static uint16_t tftp_block = 0;
static uint16_t tftp_server_port = 0;
static uint8_t  tftp_server_mac[6];
static uint32_t tftp_bytes_received = 0;
static uint8_t  *tftp_buffer = NULL;  // Where to store downloaded data
static uint32_t tftp_buffer_size = 0;

/* =======================
 * Tiny helpers
 * ======================= */

static inline void delay(void) { asm volatile("nop"); }

static inline void eth_set(uint32_t m) { ETH_REG |=  m; }
static inline void eth_clr(uint32_t m) { ETH_REG &= ~m; }

static inline void uart_putc(char c) { UART = c; }

// Manual byte swap functions (no runtime library needed)
static inline uint16_t bswap16(uint16_t x) {
    return (x >> 8) | (x << 8);
}

static inline uint32_t bswap32(uint32_t x) {
    return ((x >> 24) & 0xFF) |
           ((x >> 8) & 0xFF00) |
           ((x << 8) & 0xFF0000) |
           ((x << 24) & 0xFF000000);
}

static void uart_puthex(uint16_t v)
{
    const char *h = "0123456789ABCDEF";
    uart_putc(h[(v >> 12) & 0xF]);
    uart_putc(h[(v >>  8) & 0xF]);
    uart_putc(h[(v >>  4) & 0xF]);
    uart_putc(h[(v >>  0) & 0xF]);
    uart_putc(' ');
}

static void uart_putdec(uint8_t n) {
    if (n >= 100) uart_putc('0' + (n / 100));
    if (n >= 10) uart_putc('0' + ((n / 10) % 10));
    uart_putc('0' + (n % 10));
}

void uart_puts(const char *p)
{
    while (*p) uart_putc(*p++);
}

/* =======================
 * SPI bitbang
 * ======================= */

static void spi_write_bit(int b)
{
    if (b) eth_set(ETH_COPI); else eth_clr(ETH_COPI);
    delay();
    eth_set(ETH_SCLK);
    delay();
    eth_clr(ETH_SCLK);
}

static int spi_read_bit(void)
{
    eth_set(ETH_SCLK);
    delay();
    int b = (ETH_REG & ETH_CIPO) ? 1 : 0;
    eth_clr(ETH_SCLK);
    delay();
    return b;
}

static void spi_write_byte(uint8_t v)
{
    for (int i = 7; i >= 0; i--)
        spi_write_bit((v >> i) & 1);
}

static uint8_t spi_read_byte(void)
{
    uint8_t v = 0;
    for (int i = 7; i >= 0; i--)
        v |= spi_read_bit() << i;
    return v;
}

/* =======================
 * KSZ8851 access
 * ======================= */

static uint16_t ksz8851_reg_read(uint8_t reg)
{
    // ✓ Fixed: Same byte enable logic as write
    uint8_t be = (reg & 2) == 0 ? 0b0011 : 0b1100;
    uint8_t c0 = (0b00 << 6) | (be << 2) | (reg >> 6);
    uint8_t c1 = (reg << 2) & 0xF0;

    eth_clr(ETH_CS);
    delay();

    spi_write_byte(c0);
    spi_write_byte(c1);

    uint8_t lo = spi_read_byte();
    uint8_t hi = spi_read_byte();

    eth_set(ETH_CS);
    delay();

    return (hi << 8) | lo;
}

static void ksz8851_reg_write(uint8_t reg, uint16_t v)
{
    // ✓ Fixed: Corrected byte enable (was inverted)
    uint8_t be = (reg & 2) == 0 ? 0b0011 : 0b1100;
    uint8_t c0 = (0b01 << 6) | (be << 2) | (reg >> 6);
    uint8_t c1 = (reg << 2) & 0xF0;

    eth_clr(ETH_CS);
    delay();

    spi_write_byte(c0);
    spi_write_byte(c1);
    spi_write_byte(v & 0xFF);
    spi_write_byte(v >> 8);

    eth_set(ETH_CS);
    delay();
}

static void ksz8851_reg_set(uint8_t reg, uint16_t mask)
{
    uint16_t old = ksz8851_reg_read(reg);
    ksz8851_reg_write(reg, old | mask);
}

static void ksz8851_reg_clear(uint8_t reg, uint16_t mask)
{
    uint16_t old = ksz8851_reg_read(reg);
    ksz8851_reg_write(reg, old & ~mask);
}

static void ksz8851_enable_rx_promisc(void)
{
    // ✓ Fixed: Using correct register addresses from header
    
    // Configure Receive Frame Threshold for one frame
    ksz8851_reg_write(ETH_RXFCTR, 0x0001);
    
    // Enable QMU Receive flow control / Receive all broadcast frames / 
    // Receive unicast frames, and IP/TCP/UDP checksum verification
    ksz8851_reg_write(ETH_RXCR1, 0x7CE0);
    
    // Enable QMU Receive UDP Lite frame checksum verification,
    // IPv6 UDP fragment frame pass, and single-frame data burst
    ksz8851_reg_write(ETH_RXCR2, 0x009C);
    
    // ✓ Fixed: Correct RXQCR register (was 0x78, now 0x82)
    // Enable Frame Count Threshold and Auto-Dequeue using header constants
    ksz8851_reg_write(ETH_RXQCR, RxFrameCountThresholdEnable | AutoDequeueRxQFrameEnable);
    
    // Enable QMU Receive
    ksz8851_reg_set(ETH_RXCR1, 1 << 0);
}

static void ksz8851_drop_error_frame(void)
{
    ksz8851_reg_set(ETH_RXQCR, ReleaseRxErrorFrame);
    
    // Wait until the frame is dropped
    while (ksz8851_reg_read(ETH_RXQCR) & ReleaseRxErrorFrame);
}

static void send_arp_reply(const uint8_t *target_mac, const uint8_t *target_ip)
{
    uint8_t packet[42];  // 14-byte Ethernet + 28-byte ARP
    int idx = 0;
    
    // Ethernet header (14 bytes)
    packet[idx++] = target_mac[0];  // Dest MAC
    packet[idx++] = target_mac[1];
    packet[idx++] = target_mac[2];
    packet[idx++] = target_mac[3];
    packet[idx++] = target_mac[4];
    packet[idx++] = target_mac[5];
    
    packet[idx++] = MY_MAC[0];       // Source MAC
    packet[idx++] = MY_MAC[1];
    packet[idx++] = MY_MAC[2];
    packet[idx++] = MY_MAC[3];
    packet[idx++] = MY_MAC[4];
    packet[idx++] = MY_MAC[5];
    
    packet[idx++] = 0x08;           // EtherType: ARP (0x0806)
    packet[idx++] = 0x06;
    
    // ARP packet (28 bytes)
    packet[idx++] = 0x00;           // Hardware type: Ethernet (0x0001)
    packet[idx++] = 0x01;
    
    packet[idx++] = 0x08;           // Protocol type: IPv4 (0x0800)
    packet[idx++] = 0x00;
    
    packet[idx++] = 0x06;           // Hardware size: 6
    packet[idx++] = 0x04;           // Protocol size: 4
    
    packet[idx++] = 0x00;           // Operation: Reply (0x0002)
    packet[idx++] = 0x02;
    
    packet[idx++] = MY_MAC[0];       // Sender MAC (us)
    packet[idx++] = MY_MAC[1];
    packet[idx++] = MY_MAC[2];
    packet[idx++] = MY_MAC[3];
    packet[idx++] = MY_MAC[4];
    packet[idx++] = MY_MAC[5];
    
    packet[idx++] = (uint8_t)(MY_IP>>24);        // Sender IP (us)
    packet[idx++] = (uint8_t)(MY_IP>>16);
    packet[idx++] = (uint8_t)(MY_IP>>8);
    packet[idx++] = (uint8_t)MY_IP;
    
    packet[idx++] = target_mac[0];  // Target MAC (requester)
    packet[idx++] = target_mac[1];
    packet[idx++] = target_mac[2];
    packet[idx++] = target_mac[3];
    packet[idx++] = target_mac[4];
    packet[idx++] = target_mac[5];
    
    packet[idx++] = target_ip[0];   // Target IP (requester)
    packet[idx++] = target_ip[1];
    packet[idx++] = target_ip[2];
    packet[idx++] = target_ip[3];
    
    // Now transmit using KSZ8851
    uint16_t len = 42;
    
    // Wait for TX buffer space
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= len + 4) break;
    }
    
    // Start QMU DMA
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
    
    eth_clr(ETH_CS);
    spi_write_byte(0xC0);  // TX FIFO write command
    
    // Write control word (TXIC=1) and byte count
    spi_write_byte(0x00);
    spi_write_byte(0x80);
    spi_write_byte(len & 0xFF);
    spi_write_byte(len >> 8);
    
    // Write packet data
    for (int i = 0; i < len; i++) {
        spi_write_byte(packet[i]);
    }
    
    // Pad to dword alignment
    uint32_t pad = (-len) & 0x3;
    for (int i = 0; i < pad; i++) {
        spi_write_byte(0);
    }
    
    eth_set(ETH_CS);
    
    // Stop QMU DMA
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);
    
    // Manual enqueue
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
    
    uart_puts(">>> ARP reply sent!\n");
}

/* =======================
 * IP checksum
 * ======================= */

static uint16_t ip_checksum(const void *p, int len)
{
    const uint8_t *bytes = p;
    uint32_t s = 0;
    
    // Sum 16-bit words in network byte order (big-endian)
    while (len > 1) {
        s += (bytes[0] << 8) | bytes[1];
        bytes += 2;
        len -= 2;
    }
    
    // Handle odd byte if present (goes in high byte position)
    if (len) s += bytes[0] << 8;
    
    // Fold 32-bit sum to 16 bits
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    
    return ~s;
}

/* =======================
 * DHCP Protocol
 * ======================= */

#define DHCP_BOOTREQUEST  1
#define DHCP_BOOTREPLY    2

#define DHCP_DISCOVER  1
#define DHCP_OFFER     2
#define DHCP_REQUEST   3
#define DHCP_ACK       5

// DHCP options
#define DHCP_OPT_SUBNET_MASK    1
#define DHCP_OPT_ROUTER         3
#define DHCP_OPT_DNS            6
#define DHCP_OPT_REQUESTED_IP  50
#define DHCP_OPT_LEASE_TIME    51
#define DHCP_OPT_MSG_TYPE      53
#define DHCP_OPT_SERVER_ID     54
#define DHCP_OPT_PARAM_LIST    55
#define DHCP_OPT_END          255

struct dhcp_packet {
    uint8_t  op;          // 1 = request, 2 = reply
    uint8_t  htype;       // Hardware type (1 = Ethernet)
    uint8_t  hlen;        // Hardware address length (6 for MAC)
    uint8_t  hops;        // Hops
    uint32_t xid;         // Transaction ID
    uint16_t secs;        // Seconds elapsed
    uint16_t flags;       // Flags (0x8000 = broadcast)
    uint32_t ciaddr;      // Client IP address
    uint32_t yiaddr;      // Your (client) IP address
    uint32_t siaddr;      // Server IP address
    uint32_t giaddr;      // Gateway IP address
    uint8_t  chaddr[16];  // Client hardware address
    uint8_t  sname[64];   // Server name
    uint8_t  file[128];   // Boot file name
    uint32_t magic;       // Magic cookie (0x63825363)
    uint8_t  options[312]; // Options
} __attribute__((packed));

static void send_dhcp_packet(uint8_t msg_type, uint32_t requested_ip, uint32_t server_ip)
{
    uint8_t packet[600];  // Ethernet (14) + IP (20) + UDP (8) + DHCP (552) = 594 bytes
    uint8_t *p = packet;
    
    // Ethernet header (14 bytes) - broadcast
    for (int i = 0; i < 6; i++) *p++ = 0xFF;  // Broadcast MAC
    for (int i = 0; i < 6; i++) *p++ = MY_MAC[i];
    *p++ = 0x08; *p++ = 0x00;  // EtherType: IPv4
    
    // IP header (20 bytes)
    uint8_t *ip_header = p;
    *p++ = 0x45;  // Version 4, IHL 5
    *p++ = 0x00;  // TOS
    uint16_t ip_len = 20 + 8 + sizeof(struct dhcp_packet);
    *p++ = ip_len >> 8;
    *p++ = ip_len & 0xFF;
    *p++ = 0x00; *p++ = 0x00;  // ID
    *p++ = 0x00; *p++ = 0x00;  // Flags
    *p++ = 64;    // TTL
    *p++ = 17;    // Protocol: UDP
    *p++ = 0x00; *p++ = 0x00;  // Checksum (calculate later)
    
    // Source IP: 0.0.0.0 for DISCOVER/REQUEST, our IP for RENEW
    *p++ = 0x00; *p++ = 0x00; *p++ = 0x00; *p++ = 0x00;
    
    // Dest IP: 255.255.255.255 (broadcast)
    *p++ = 0xFF; *p++ = 0xFF; *p++ = 0xFF; *p++ = 0xFF;
    
    // Calculate IP checksum
    uint16_t ip_csum = ip_checksum(ip_header, 20);
    ip_header[10] = ip_csum >> 8;
    ip_header[11] = ip_csum & 0xFF;
    
    // UDP header (8 bytes)
    *p++ = 0x00; *p++ = 68;  // Source port (68 = DHCP client)
    *p++ = 0x00; *p++ = 67;  // Dest port (67 = DHCP server)
    uint16_t udp_len = 8 + sizeof(struct dhcp_packet);
    *p++ = udp_len >> 8;
    *p++ = udp_len & 0xFF;
    *p++ = 0x00; *p++ = 0x00;  // Checksum (optional for UDP)
    
    // DHCP packet
    struct dhcp_packet *dhcp = (struct dhcp_packet *)p;
    
    // Clear the DHCP packet
    for (int i = 0; i < sizeof(struct dhcp_packet); i++) {
        ((uint8_t *)dhcp)[i] = 0;
    }
    
    dhcp->op = DHCP_BOOTREQUEST;
    dhcp->htype = 1;  // Ethernet
    dhcp->hlen = 6;
    dhcp->hops = 0;
    dhcp->xid = bswap32(dhcp_xid);
    dhcp->secs = 0;
    dhcp->flags = bswap16(0x8000);  // Broadcast flag
    dhcp->ciaddr = 0;
    dhcp->yiaddr = 0;
    dhcp->siaddr = 0;
    dhcp->giaddr = 0;
    
    // Client hardware address
    for (int i = 0; i < 6; i++) dhcp->chaddr[i] = MY_MAC[i];
    
    // Magic cookie
    dhcp->magic = bswap32(0x63825363);
    
    // DHCP options
    uint8_t *opt = dhcp->options;
    
    // Option 53: DHCP Message Type
    *opt++ = DHCP_OPT_MSG_TYPE;
    *opt++ = 1;
    *opt++ = msg_type;
    
    if (msg_type == DHCP_REQUEST && requested_ip != 0) {
        // Option 50: Requested IP Address
        *opt++ = DHCP_OPT_REQUESTED_IP;
        *opt++ = 4;
        *opt++ = (requested_ip >> 24) & 0xFF;
        *opt++ = (requested_ip >> 16) & 0xFF;
        *opt++ = (requested_ip >> 8) & 0xFF;
        *opt++ = requested_ip & 0xFF;
        
        // Option 54: Server Identifier
        if (server_ip != 0) {
            *opt++ = DHCP_OPT_SERVER_ID;
            *opt++ = 4;
            *opt++ = (server_ip >> 24) & 0xFF;
            *opt++ = (server_ip >> 16) & 0xFF;
            *opt++ = (server_ip >> 8) & 0xFF;
            *opt++ = server_ip & 0xFF;
        }
    }
    
    // Option 55: Parameter Request List
    *opt++ = DHCP_OPT_PARAM_LIST;
    *opt++ = 3;
    *opt++ = DHCP_OPT_SUBNET_MASK;
    *opt++ = DHCP_OPT_ROUTER;
    *opt++ = DHCP_OPT_DNS;
    
    // Option 255: End
    *opt++ = DHCP_OPT_END;
    
    // Transmit the packet
    uint16_t total_len = 14 + ip_len;
    
    uart_puts("Sending DHCP packet (");
    uart_puthex(total_len);
    uart_puts(" bytes)...\n");
    
    // Wait for TX buffer space
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= total_len + 4) break;
    }
    
    // Start QMU DMA
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
    
    eth_clr(ETH_CS);
    spi_write_byte(0xC0);  // TX FIFO write command
    
    // Write control word (TXIC=1) and byte count
    spi_write_byte(0x00);
    spi_write_byte(0x80);
    spi_write_byte(total_len & 0xFF);
    spi_write_byte(total_len >> 8);
    
    // Write packet data
    for (int i = 0; i < total_len; i++) {
        spi_write_byte(packet[i]);
    }
    
    // Pad to dword alignment
    uint32_t pad = (-total_len) & 0x3;
    for (int i = 0; i < pad; i++) {
        spi_write_byte(0);
    }
    
    eth_set(ETH_CS);
    
    // Stop QMU DMA
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);
    
    // Manual enqueue
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
    
    if (msg_type == DHCP_DISCOVER) {
        uart_puts(">>> DHCP DISCOVER sent\n");
    } else if (msg_type == DHCP_REQUEST) {
        uart_puts(">>> DHCP REQUEST sent\n");
    }
}

static void handle_dhcp_packet(const uint8_t *dhcp_data, uint16_t dhcp_len)
{
    // Minimum DHCP header is 240 bytes (without options)
    // struct up to magic cookie: 1+1+1+1+4+2+2+16+16+64+128+4 = 240
    const uint16_t MIN_DHCP_SIZE = 240;
    
    if (dhcp_len < MIN_DHCP_SIZE) {
        uart_puts("  DHCP packet too small\n");
        return;
    }
    
    const struct dhcp_packet *dhcp = (const struct dhcp_packet *)dhcp_data;
    
    // Check transaction ID
    if (dhcp->xid != bswap32(dhcp_xid)) {
        uart_puts("  DHCP XID mismatch: got ");
        uart_puthex(bswap32(dhcp->xid) >> 16);
        uart_puthex(bswap32(dhcp->xid) & 0xFFFF);
        uart_puts(" expected ");
        uart_puthex(dhcp_xid >> 16);
        uart_puthex(dhcp_xid & 0xFFFF);
        uart_putc('\n');
        return;
    }
    
    // Parse options to find message type
    const uint8_t *opt = dhcp->options;
    uint8_t msg_type = 0;
    uint32_t offered_ip = 0;
    uint32_t server_id = 0;
    uint32_t subnet = 0;
    uint32_t router = 0;
    
    while (opt < dhcp->options + 312) {
        uint8_t opt_type = *opt++;
        if (opt_type == DHCP_OPT_END) break;
        
        uint8_t opt_len = *opt++;
        
        switch (opt_type) {
            case DHCP_OPT_MSG_TYPE:
                if (opt_len == 1) msg_type = *opt;
                break;
            case DHCP_OPT_SERVER_ID:
                if (opt_len == 4) {
                    server_id = (opt[0] << 24) | (opt[1] << 16) | (opt[2] << 8) | opt[3];
                }
                break;
            case DHCP_OPT_SUBNET_MASK:
                if (opt_len == 4) {
                    subnet = (opt[0] << 24) | (opt[1] << 16) | (opt[2] << 8) | opt[3];
                }
                break;
            case DHCP_OPT_ROUTER:
                if (opt_len >= 4) {
                    router = (opt[0] << 24) | (opt[1] << 16) | (opt[2] << 8) | opt[3];
                }
                break;
        }
        
        opt += opt_len;
    }
    
    offered_ip = bswap32(dhcp->yiaddr);
    
    if (msg_type == DHCP_OFFER && dhcp_state == DHCP_STATE_SELECTING) {
        uart_puts("<<< DHCP OFFER received\n");
        uart_puts("    Offered IP: ");
        uart_putdec((offered_ip >> 24) & 0xFF); uart_putc('.');
        uart_putdec((offered_ip >> 16) & 0xFF); uart_putc('.');
        uart_putdec((offered_ip >> 8) & 0xFF); uart_putc('.');
        uart_putdec(offered_ip & 0xFF); uart_putc('\n');
        
        // Send DHCP REQUEST
        dhcp_state = DHCP_STATE_REQUESTING;
        send_dhcp_packet(DHCP_REQUEST, offered_ip, server_id);
    }
    else if (msg_type == DHCP_ACK && dhcp_state == DHCP_STATE_REQUESTING) {
        uart_puts("<<< DHCP ACK received\n");
        
        // Configure our IP address
        MY_IP = offered_ip;
        DHCP_SERVER_IP = server_id;
        SUBNET_MASK = subnet;
        SERVER_IP = router;
        
        uart_puts("    IP Address: ");
        uart_putdec((MY_IP >> 24) & 0xFF); uart_putc('.');
        uart_putdec((MY_IP >> 16) & 0xFF); uart_putc('.');
        uart_putdec((MY_IP >> 8) & 0xFF); uart_putc('.');
        uart_putdec(MY_IP & 0xFF); uart_putc('\n');
        
        uart_puts("    Subnet Mask: ");
        uart_putdec((subnet >> 24) & 0xFF); uart_putc('.');
        uart_putdec((subnet >> 16) & 0xFF); uart_putc('.');
        uart_putdec((subnet >> 8) & 0xFF); uart_putc('.');
        uart_putdec(subnet & 0xFF); uart_putc('\n');
        
        uart_puts("    Gateway: ");
        uart_putdec((router >> 24) & 0xFF); uart_putc('.');
        uart_putdec((router >> 16) & 0xFF); uart_putc('.');
        uart_putdec((router >> 8) & 0xFF); uart_putc('.');
        uart_putdec(router & 0xFF); uart_putc('\n');
        
        dhcp_state = DHCP_STATE_BOUND;
    }
}

/* =======================
 * TFTP Protocol
 * ======================= */

static void send_tftp_request(const char *filename, uint32_t server_ip, const uint8_t *server_mac)
{
    uint8_t packet[600];
    uint8_t *p = packet;
    
    // Ethernet header
    for (int i = 0; i < 6; i++) *p++ = server_mac[i];  // Dest MAC
    for (int i = 0; i < 6; i++) *p++ = MY_MAC[i];      // Source MAC
    *p++ = 0x08; *p++ = 0x00;  // EtherType: IPv4
    
    // IP header
    uint8_t *ip_header = p;
    *p++ = 0x45;  // Version 4, IHL 5
    *p++ = 0x00;  // TOS
    
    // Calculate lengths (will fill in later)
    uint8_t *ip_len_ptr = p;
    p += 2;  // IP length placeholder
    
    *p++ = 0x00; *p++ = 0x00;  // ID
    *p++ = 0x00; *p++ = 0x00;  // Flags
    *p++ = 64;    // TTL
    *p++ = 17;    // Protocol: UDP
    *p++ = 0x00; *p++ = 0x00;  // Checksum (calculate later)
    
    // Source IP (us)
    *p++ = (MY_IP >> 24) & 0xFF;
    *p++ = (MY_IP >> 16) & 0xFF;
    *p++ = (MY_IP >> 8) & 0xFF;
    *p++ = MY_IP & 0xFF;
    
    // Dest IP (TFTP server)
    *p++ = (server_ip >> 24) & 0xFF;
    *p++ = (server_ip >> 16) & 0xFF;
    *p++ = (server_ip >> 8) & 0xFF;
    *p++ = server_ip & 0xFF;
    
    // UDP header
    uint8_t *udp_start = p;
    
    // Source port (random high port)
    *p++ = 0x80; *p++ = 0x00;  // Port 32768
    
    // Dest port (TFTP = 69)
    *p++ = 0x00; *p++ = 0x45;
    
    uint8_t *udp_len_ptr = p;
    p += 2;  // UDP length placeholder
    *p++ = 0x00; *p++ = 0x00;  // UDP checksum (optional)
    
    // TFTP RRQ packet
    uint8_t *tftp_start = p;
    
    // Opcode: RRQ (1)
    *p++ = 0x00; *p++ = 0x01;
    
    // Save filename for printing later
    const char *filename_orig = filename;
    
    // Filename (null-terminated)
    while (*filename) *p++ = *filename++;
    *p++ = 0x00;
    
    // Mode: "octet" (null-terminated)
    const char *mode = "octet";
    while (*mode) *p++ = *mode++;
    *p++ = 0x00;
    
    // Calculate lengths
    uint16_t tftp_len = p - tftp_start;
    uint16_t udp_len = 8 + tftp_len;
    uint16_t ip_len = 20 + udp_len;
    
    udp_len_ptr[0] = udp_len >> 8;
    udp_len_ptr[1] = udp_len & 0xFF;
    
    ip_len_ptr[0] = ip_len >> 8;
    ip_len_ptr[1] = ip_len & 0xFF;
    
    // Calculate IP checksum
    uint16_t ip_csum = ip_checksum(ip_header, 20);
    ip_header[10] = ip_csum >> 8;
    ip_header[11] = ip_csum & 0xFF;
    
    uint16_t total_len = 14 + ip_len;
    
    // Transmit
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= total_len + 4) break;
    }
    
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
    eth_clr(ETH_CS);
    spi_write_byte(0xC0);
    spi_write_byte(0x00);
    spi_write_byte(0x80);
    spi_write_byte(total_len & 0xFF);
    spi_write_byte(total_len >> 8);
    
    for (int i = 0; i < total_len; i++) {
        spi_write_byte(packet[i]);
    }
    
    uint32_t pad = (-total_len) & 0x3;
    for (int i = 0; i < pad; i++) {
        spi_write_byte(0);
    }
    
    eth_set(ETH_CS);
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
    
    uart_puts(">>> TFTP RRQ sent for: ");
    uart_puts(filename_orig);
    uart_putc('\n');
}

static void send_tftp_ack(uint16_t block, uint16_t server_port)
{
    uint8_t packet[128];
    uint8_t *p = packet;
    
    // Ethernet header
    for (int i = 0; i < 6; i++) *p++ = tftp_server_mac[i];
    for (int i = 0; i < 6; i++) *p++ = MY_MAC[i];
    *p++ = 0x08; *p++ = 0x00;
    
    // IP header
    uint8_t *ip_header = p;
    *p++ = 0x45;
    *p++ = 0x00;
    uint16_t ip_len = 20 + 8 + 4;  // IP + UDP + TFTP ACK
    *p++ = ip_len >> 8;
    *p++ = ip_len & 0xFF;
    *p++ = 0x00; *p++ = 0x00;
    *p++ = 0x00; *p++ = 0x00;
    *p++ = 64;
    *p++ = 17;
    *p++ = 0x00; *p++ = 0x00;
    
    *p++ = (MY_IP >> 24) & 0xFF;
    *p++ = (MY_IP >> 16) & 0xFF;
    *p++ = (MY_IP >> 8) & 0xFF;
    *p++ = MY_IP & 0xFF;
    
    *p++ = (tftp_server_ip >> 24) & 0xFF;
    *p++ = (tftp_server_ip >> 16) & 0xFF;
    *p++ = (tftp_server_ip >> 8) & 0xFF;
    *p++ = tftp_server_ip & 0xFF;
    
    uint16_t ip_csum = ip_checksum(ip_header, 20);
    ip_header[10] = ip_csum >> 8;
    ip_header[11] = ip_csum & 0xFF;
    
    // UDP header
    *p++ = 0x80; *p++ = 0x00;  // Source port 32768
    *p++ = server_port >> 8;
    *p++ = server_port & 0xFF;
    *p++ = 0x00; *p++ = 0x0C;  // Length: 12 (8 + 4)
    *p++ = 0x00; *p++ = 0x00;  // Checksum
    
    // TFTP ACK
    *p++ = 0x00; *p++ = 0x04;  // Opcode: ACK
    *p++ = block >> 8;
    *p++ = block & 0xFF;
    
    uint16_t total_len = 14 + ip_len;
    
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= total_len + 4) break;
    }
    
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
    eth_clr(ETH_CS);
    spi_write_byte(0xC0);
    spi_write_byte(0x00);
    spi_write_byte(0x80);
    spi_write_byte(total_len & 0xFF);
    spi_write_byte(total_len >> 8);
    
    for (int i = 0; i < total_len; i++) {
        spi_write_byte(packet[i]);
    }
    
    uint32_t pad = (-total_len) & 0x3;
    for (int i = 0; i < pad; i++) {
        spi_write_byte(0);
    }
    
    eth_set(ETH_CS);
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
}

static void handle_tftp_data(const uint8_t *data, uint16_t len, 
                             const uint8_t *src_mac, uint16_t src_port)
{
    if (len < 4) return;  // Need at least opcode + block number
    
    uint16_t opcode = (data[0] << 8) | data[1];
    
    if (opcode == TFTP_OP_DATA) {
        uint16_t block = (data[2] << 8) | data[3];
        const uint8_t *payload = data + 4;
        uint16_t payload_len = len - 4;
        
        uart_puts("  TFTP DATA block ");
        uart_puthex(block);
        uart_puts(" (");
        uart_puthex(payload_len);
        uart_puts(" bytes)\n");
        
        // First block - save server info
        if (block == 1) {
            tftp_server_port = src_port;
            for (int i = 0; i < 6; i++) {
                tftp_server_mac[i] = src_mac[i];
            }
        }
        
        // Check if this is the expected block
        if (block == tftp_block + 1) {
            tftp_block = block;
            
            // Store data if buffer provided
            if (tftp_buffer && (tftp_bytes_received + payload_len) <= tftp_buffer_size) {
                for (int i = 0; i < payload_len; i++) {
                    tftp_buffer[tftp_bytes_received++] = payload[i];
                }
            }
            
            // Send ACK
            send_tftp_ack(block, src_port);
            
            // Check if transfer complete (last block < 512 bytes)
            if (payload_len < 512) {
                uart_puts("<<< TFTP transfer complete: ");
                uart_puthex(tftp_bytes_received >> 16);
                uart_puthex(tftp_bytes_received & 0xFFFF);
                uart_puts(" bytes\n");
                tftp_state = TFTP_STATE_COMPLETE;
            }
        }
        else {
            // Wrong block, resend ACK for last good block
            uart_puts("  TFTP unexpected block (resending ACK)\n");
            send_tftp_ack(tftp_block, src_port);
        }
    }
    else if (opcode == TFTP_OP_ERROR) {
        uint16_t error_code = (data[2] << 8) | data[3];
        uart_puts("<<< TFTP ERROR: ");
        uart_puthex(error_code);
        uart_putc('\n');
        tftp_state = TFTP_STATE_ERROR;
    }
}

// Helper function to start a TFTP download
void tftp_get(const char *filename, uint32_t server_ip, const uint8_t *server_mac,
              uint8_t *buffer, uint32_t buffer_size)
{
    tftp_state = TFTP_STATE_READING;
    tftp_block = 0;
    tftp_bytes_received = 0;
    tftp_buffer = buffer;
    tftp_buffer_size = buffer_size;
    
    send_tftp_request(filename, server_ip, server_mac);
}

static void send_icmp_reply(const uint8_t *src_mac, const uint8_t *src_ip, 
                           const uint8_t *icmp_data, uint16_t icmp_len)
{
    // Calculate total packet length
    uint16_t ip_total_len = 20 + icmp_len;  // IP header + ICMP
    uint16_t eth_total_len = 14 + ip_total_len;  // Ethernet + IP + ICMP
    
    // Allocate packet buffer on stack (max ethernet frame size)
    uint8_t packet[1500];
    uint8_t *p = packet;
    
    // Ethernet header (14 bytes)
    for (int i = 0; i < 6; i++) *p++ = src_mac[i];  // Dest MAC
    for (int i = 0; i < 6; i++) *p++ = MY_MAC[i];   // Source MAC
    *p++ = 0x08; *p++ = 0x00;  // EtherType: IPv4
    
    // IP header (20 bytes)
    uint8_t *ip_header = p;
    *p++ = 0x45;  // Version 4, IHL 5 (20 bytes)
    *p++ = 0x00;  // TOS
    *p++ = ip_total_len >> 8;    // Total length (high)
    *p++ = ip_total_len & 0xFF;  // Total length (low)
    *p++ = 0x00; *p++ = 0x00;  // ID
    *p++ = 0x00; *p++ = 0x00;  // Flags, Fragment offset
    *p++ = 64;    // TTL
    *p++ = 1;     // Protocol: ICMP
    *p++ = 0x00; *p++ = 0x00;  // Checksum (calculate later)
    
    // Source IP (us)
    *p++ = (MY_IP >> 24) & 0xFF;
    *p++ = (MY_IP >> 16) & 0xFF;
    *p++ = (MY_IP >> 8) & 0xFF;
    *p++ = MY_IP & 0xFF;
    
    // Dest IP (them)
    for (int i = 0; i < 4; i++) *p++ = src_ip[i];
    
    // Calculate IP checksum
    uint16_t ip_csum = ip_checksum(ip_header, 20);
    ip_header[10] = ip_csum >> 8;
    ip_header[11] = ip_csum & 0xFF;
    
    // ICMP header + data
    uint8_t *icmp_header = p;
    *p++ = 0;  // Type: Echo Reply
    *p++ = 0;  // Code: 0
    *p++ = 0x00; *p++ = 0x00;  // Checksum (calculate later)
    
    // Copy ICMP ID, Sequence, and payload from request
    for (int i = 4; i < icmp_len; i++) {
        *p++ = icmp_data[i];
    }
    
    // Calculate ICMP checksum
    uint16_t icmp_csum = ip_checksum(icmp_header, icmp_len);
    icmp_header[2] = icmp_csum >> 8;
    icmp_header[3] = icmp_csum & 0xFF;
    
    // Transmit the packet
    uint16_t len = eth_total_len;
    
    // Wait for TX buffer space
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= len + 4) break;
    }
    
    // Start QMU DMA
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
    
    eth_clr(ETH_CS);
    spi_write_byte(0xC0);  // TX FIFO write command
    
    // Write control word (TXIC=1) and byte count
    spi_write_byte(0x00);
    spi_write_byte(0x80);
    spi_write_byte(len & 0xFF);
    spi_write_byte(len >> 8);
    
    // Write packet data
    for (int i = 0; i < len; i++) {
        spi_write_byte(packet[i]);
    }
    
    // Pad to dword alignment
    uint32_t pad = (-len) & 0x3;
    for (int i = 0; i < pad; i++) {
        spi_write_byte(0);
    }
    
    eth_set(ETH_CS);
    
    // Stop QMU DMA
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);
    
    // Manual enqueue
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
    
    uart_puts(">>> Ping reply sent!\n");
}

void rx_poll(void)
{
    // ✓ Read interrupt status register
    uint16_t isr = ksz8851_reg_read(ETH_ISR);
    
    // Check if RX interrupt is pending (bit 13)
    if (!(isr & (1 << 13))) {
        return;  // No packets waiting
    }
    
    // ✓ Clear the RX interrupt by writing 1 to bit 13
    // This triggers the chip to update RXFCTR!
    ksz8851_reg_write(ETH_ISR, 1 << 13);
    
    // ✓ Read frame count
    uint16_t frames = (ksz8851_reg_read(ETH_RXFCTR) >> 8) & 0xFF;
    
    if (!frames) return;
    
    for (; frames; frames--) {
        // Read status and length
        uint16_t status = ksz8851_reg_read(ETH_RXFHSR);
        uint16_t len    = ksz8851_reg_read(ETH_RXFHBCR) & 0xFFF;

        // Check if frame is valid using header constants
        bool valid = (status & RxFrameValid) &&
                     !(status & (RxCrcError | RxRuntFrame | RxFrameTooLong | RxMiiError |
                                 RxUdpFrameChecksumStatus | RxTcpFrameChecksumStatus |
                                 RxIpFrameChecksumStatus | RxIcmpFrameChecksumStatus));
        
        if (!valid || len < 14 || len > 1536) {
            ksz8851_drop_error_frame();
            continue;
        }

        uart_puts("\nlen=");
        uart_puthex(len);
        uart_puts(" status=");
        uart_puthex(status);

        // ✓ Allocate frame buffer on stack (VLA)
        uint8_t frame[len];

        // Reset FIFO pointer and start DMA
        ksz8851_reg_write(ETH_RXFDPR, 0x4000);
        ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);
        
        eth_clr(ETH_CS);
        spi_write_byte(0x80);   // RX FIFO read command

        // Skip 8 dummy bytes (4 dummy word + 4 header bytes)
        for (int i = 0; i < 8; i++)
            spi_read_byte();

        // ✓ Read entire frame into buffer
        for (int i = 0; i < len; i++) {
            frame[i] = spi_read_byte();
        }

        // Read dword alignment padding
        int pad = (-len) & 0x3;
        for (int i = 0; i < pad; i++)
            spi_read_byte();

        eth_set(ETH_CS);

        // Stop DMA
        ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);

        // ✓ Now parse the frame from the buffer
        uint8_t *p = frame;
        
        // Ethernet header (14 bytes)
        uint8_t *dst_mac = p; p += 6;
        uint8_t *src_mac = p; p += 6;
        uint16_t ethertype = (p[0] << 8) | p[1]; p += 2;

        // Print what we received
        uart_puts("\nDest: ");
        for (int i = 0; i < 6; i++)
            uart_puthex(dst_mac[i]);

        uart_puts("\nSource: ");
        for (int i = 0; i < 6; i++)
            uart_puthex(src_mac[i]);

        uart_puts("\nEtherType: ");
        uart_puthex(ethertype);

        // Handle different protocols
        if (ethertype == 0x0806) {  // ARP
	    link_up = 1;
            uart_puts(" (ARP)\n");
            
            // ARP packet structure
            uint16_t hw_type    = (p[0] << 8) | p[1]; p += 2;
            uint16_t proto_type = (p[0] << 8) | p[1]; p += 2;
            uint8_t  hw_size    = *p++;
            uint8_t  proto_size = *p++;
            uint16_t operation  = (p[0] << 8) | p[1]; p += 2;
            
            uint8_t *sender_mac = p; p += 6;
            uint8_t *sender_ip  = p; p += 4;
            uint8_t *target_mac = p; p += 6;
            uint8_t *target_ip  = p; p += 4;

            uart_puts("Operation: ");
            uart_puthex(operation);
            uart_putc('\n');

            uart_puts("Sender IP: ");
            for (int i = 0; i < 4; i++) {
                uart_putdec(sender_ip[i]);
                if (i < 3) uart_putc('.');
            }
            uart_putc('\n');

            uart_puts("Target IP: ");
            for (int i = 0; i < 4; i++) {
                uart_putdec(target_ip[i]);
                if (i < 3) uart_putc('.');
            }
            uart_putc('\n');

            // ✓ Check if they're asking for OUR IP
            if (operation == 1 &&  // ARP request
                MY_IP != 0 &&      // Only respond if we have an IP
                target_ip[0] == ((MY_IP >> 24) & 0xFF) &&
                target_ip[1] == ((MY_IP >> 16) & 0xFF) &&
                target_ip[2] == ((MY_IP >> 8) & 0xFF) &&
                target_ip[3] == (MY_IP & 0xFF)) {

                uart_puts(">>> ARP request for ME! Sending reply...\n");
                send_arp_reply(sender_mac, sender_ip);
            }
        }
        else if (ethertype == 0x0800) {  // IPv4
            uart_puts(" (IPv4)\n");
            
            // IP header
            uint8_t  version_ihl = *p++;
            uint8_t  tos         = *p++;
            uint16_t ip_len      = (p[0] << 8) | p[1]; p += 2;
            uint16_t ip_id       = (p[0] << 8) | p[1]; p += 2;
            uint16_t ip_frag     = (p[0] << 8) | p[1]; p += 2;
            uint8_t  ttl         = *p++;
            uint8_t  protocol    = *p++;
            uint16_t ip_csum     = (p[0] << 8) | p[1]; p += 2;
            uint8_t *src_ip      = p; p += 4;
            uint8_t *dst_ip      = p; p += 4;

            uart_puts("Protocol: ");
            uart_puthex(protocol);
            uart_puts(" Src: ");
            for (int i = 0; i < 4; i++) {
                uart_putdec(src_ip[i]);
                if (i < 3) uart_putc('.');
            }
            uart_puts(" Dst: ");
            for (int i = 0; i < 4; i++) {
                uart_putdec(dst_ip[i]);
                if (i < 3) uart_putc('.');
            }
            uart_putc('\n');

            // Check if packet is for us or broadcast
            bool for_us = false;
            bool is_broadcast = (dst_ip[0] == 0xFF && dst_ip[1] == 0xFF && 
                                dst_ip[2] == 0xFF && dst_ip[3] == 0xFF);
            
            if (MY_IP != 0) {
                for_us = (dst_ip[0] == ((MY_IP >> 24) & 0xFF) &&
                         dst_ip[1] == ((MY_IP >> 16) & 0xFF) &&
                         dst_ip[2] == ((MY_IP >> 8) & 0xFF) &&
                         dst_ip[3] == (MY_IP & 0xFF));
            }
            
            // Allow broadcast UDP (for DHCP) even without IP
            bool allow_packet = for_us || is_broadcast;

	    if (for_us && protocol == 1) {  // ICMP
			    uint8_t icmp_type = *p++;
			    uint8_t icmp_code = *p++;
			    uint16_t icmp_csum = (p[0] << 8) | p[1]; p += 2;

			    uart_puts("  ICMP type=");
			    uart_puthex(icmp_type);
			    uart_puts(" code=");
			    uart_puthex(icmp_code);
			    uart_putc('\n');

			    if (icmp_type == 8 && icmp_code == 0) {  // Echo Request (ping)
				uart_puts("  >>> PING! Sending reply...\n");

				// Calculate ICMP length (remaining payload)
				// IP header length = (version_ihl & 0x0F) * 4
				uint8_t ip_hdr_len = (version_ihl & 0x0F) * 4;
				uint16_t icmp_len = ip_len - ip_hdr_len;

				// Backup to start of ICMP data (type field)
				uint8_t *icmp_start = p - 4;  // Back up type, code, checksum

				send_icmp_reply(src_mac, src_ip, icmp_start, icmp_len);
			    }
            }                // TODO: Handle ping here in the future!
            else if (for_us && protocol == 6) {  // TCP
                uart_puts("  (TCP)\n");
            }
            else if (allow_packet && protocol == 17) {  // UDP
                // Parse UDP header
                uint16_t src_port = (p[0] << 8) | p[1]; p += 2;
                uint16_t dst_port = (p[0] << 8) | p[1]; p += 2;
                uint16_t udp_len  = (p[0] << 8) | p[1]; p += 2;
                uint16_t udp_csum = (p[0] << 8) | p[1]; p += 2;
                
                uart_puts("  (UDP) src_port=");
                uart_puthex(src_port);
                uart_puts(" dst_port=");
                uart_puthex(dst_port);
                uart_putc('\n');
                
                // Handle DHCP responses (port 68)
                if (dst_port == 68 && src_port == 67) {
                    uint16_t dhcp_len = udp_len - 8;  // UDP payload length
                    handle_dhcp_packet(p, dhcp_len);
                }
                // Handle TFTP responses (port 32768 - our client port)
                else if (dst_port == 32768 && tftp_state == TFTP_STATE_READING) {
                    uint16_t tftp_len = udp_len - 8;
                    handle_tftp_data(p, tftp_len, src_mac, src_port);
                }
            }
        }
        else {
            uart_puts(" (Unknown protocol)\n");
        }
    }
}

static void ksz8851_reset(void)
{
    eth_clr(ETH_RST);
    for (volatile int i = 0; i < 500000; i++);
    eth_set(ETH_RST);
    for (volatile int i = 0; i < 500000; i++);
}

/* =======================
 * Minimal packet structs
 * ======================= */

struct eth_hdr {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t type;
} __attribute__((packed));

struct ip_hdr {
    uint8_t  vhl;
    uint8_t  tos;
    uint16_t len;
    uint16_t id;
    uint16_t frag;
    uint8_t  ttl;
    uint8_t  proto;
    uint16_t csum;
    uint32_t src;
    uint32_t dst;
} __attribute__((packed));

struct udp_hdr {
    uint16_t sport;
    uint16_t dport;
    uint16_t len;
    uint16_t csum;
} __attribute__((packed));

/* =======================
 * TX frame (QMU)
 * ======================= */

static void ksz_tx(const void *buf, uint16_t len)
{
    // Wait until transmit buffer is available
    while (1) {
        uint16_t txmir = ksz8851_reg_read(ETH_TXMIR) & 0x0FFF;
        if (txmir >= len + 4) break;
    }

    // Start QMU DMA transfer operation
    ksz8851_reg_set(ETH_RXQCR, StartDmaAccess);

    eth_clr(ETH_CS);
    spi_write_byte(0xC0); // TX FIFO write command

    // Write control word (TXIC=1) and byte count
    spi_write_byte(0);
    spi_write_byte(0x80);
    spi_write_byte(len & 0xFF);
    spi_write_byte(len >> 8);

    // Write packet data
    const uint8_t *p = buf;
    for (int i = 0; i < len; i++)
        spi_write_byte(p[i]);

    // Pad to dword alignment
    uint32_t pad = (-len) & 0x3;
    for (int i = 0; i < pad; i++)
        spi_write_byte(0);

    eth_set(ETH_CS);

    // Stop QMU DMA transfer operation
    ksz8851_reg_clear(ETH_RXQCR, StartDmaAccess);

    // TxQ Manual-Enqueue
    ksz8851_reg_set(ETH_TXQCR, ManualEnqueueTxQFrameEnable);
}

/* =======================
 * Send one UDP packet
 * ======================= */

static void udp_send(const char *payload, int plen)
{
    uint8_t pkt[512];

    struct eth_hdr *e = (void *)pkt;
    struct ip_hdr  *i = (void *)(e + 1);
    struct udp_hdr *u = (void *)(i + 1);
    uint8_t *d        = (void *)(u + 1);

    for (int k = 0; k < 6; k++) {
        e->dst[k] = SERVER_MAC[k];
        e->src[k] = MY_MAC[k];
    }
    e->type = bswap16(0x0800);

    i->vhl   = 0x45;
    i->tos   = 0;
    i->len   = bswap16(sizeof(*i) + sizeof(*u) + plen);
    i->id    = 0;
    i->frag  = 0;
    i->ttl   = 64;
    i->proto = 17;
    i->csum  = 0;
    i->src   = bswap32(MY_IP);
    i->dst   = bswap32(SERVER_IP);
    i->csum  = ip_checksum(i, sizeof(*i));

    u->sport = bswap16(MY_PORT);
    u->dport = bswap16(SERVER_PORT);
    u->len   = bswap16(sizeof(*u) + plen);
    u->csum  = 0;

    for (int k = 0; k < plen; k++)
        d[k] = payload[k];

    ksz_tx(pkt, sizeof(*e) + sizeof(*i) + sizeof(*u) + plen);
}

void *memcpy(void *restrict dst, const void *restrict src, size_t n)
{
    uint8_t *dstp = (uint8_t *)dst;
    uint8_t *srcp = (uint8_t *)src;
    while (n--) *dstp++ = *srcp++;
    return dst;
}

/* =======================
 * Entry point
 * ======================= */

void main_eth(void)
{
    uart_puts("Hello, World\n");

    eth_set(ETH_CS);
    eth_clr(ETH_SCLK);
    eth_clr(ETH_COPI);

    ksz8851_reset();

    uint16_t id = ksz8851_reg_read(ETH_CIDER);
    uart_puts("Chip ID: ");
    uart_puthex(id);
    uart_putc('\n');
    uart_putc('\n');

    if ((id & 0xFFF0) != 0x8870) {
        uart_puts("ERROR: Unexpected Chip ID\n");
        return;
    }

    // Write MAC address
    ksz8851_reg_write(ETH_MARH, (MY_MAC[0] << 8) | MY_MAC[1]);
    ksz8851_reg_write(ETH_MARM, (MY_MAC[2] << 8) | MY_MAC[3]);
    ksz8851_reg_write(ETH_MARL, (MY_MAC[4] << 8) | MY_MAC[5]);

    // Enable QMU Transmit Frame Data Pointer Auto Increment
    ksz8851_reg_write(ETH_TXFDPR, 0x4000);
    
    // Enable QMU Transmit flow control / Transmit padding / Transmit CRC,
    // and IP/TCP/UDP checksum generation
    ksz8851_reg_write(ETH_TXCR, 0x00EE);
    
    // Enable QMU Receive Frame Data Pointer Auto Increment
    ksz8851_reg_write(ETH_RXFDPR, 0x4000);
    
    // Configure receive (promiscuous mode)
    ksz8851_enable_rx_promisc();

    // Restart Port 1 auto-negotiation
    ksz8851_reg_set(ETH_P1CR, 1 << 13);

    // Configure flow control watermarks
    ksz8851_reg_write(ETH_FCLWR, 0x0600);  // Low: 6KB available
    ksz8851_reg_write(ETH_FCHWR, 0x0400);  // High: 4KB available

    // Clear interrupt status
    ksz8851_reg_write(ETH_ISR, 0xFFFF);
    
    // Enable Link Change/Transmit/Receive interrupts
    ksz8851_reg_write(ETH_IER, 0xE000);
    
    // Enable QMU Transmit
    ksz8851_reg_set(ETH_TXCR, 1 << 0);

    uart_puts("KSZ8851 initialized\n\n");

    link_up = 0;
    dhcp_state = DHCP_STATE_INIT;
    
    // Download buffer: 0x2000-0x4000 (8KB available)
    // Stack grows downward from 0x4000 (16KB)
    uint8_t *download_buffer = (uint8_t *)0x2000;
    uint32_t download_buffer_size = 8192;  // Full 8KB
    
    uint8_t tftp_started = 0;
    
    while (1) {
        rx_poll();
	if (link_up && dhcp_state == DHCP_STATE_INIT)
	  {    
	    // Start DHCP discovery
	    uart_puts("Starting DHCP...\n");
	    dhcp_state = DHCP_STATE_SELECTING;
	    send_dhcp_packet(DHCP_DISCOVER, 0, 0);
	  }
	
	// Start TFTP download after DHCP completes
	if (dhcp_state == DHCP_STATE_BOUND && !tftp_started) {
	    tftp_started = 1;
	    uart_puts("\nStarting TFTP download...\n");
	    
	    // TFTP server IP (your Mac): 192.168.1.169
	    if (!tftp_server_ip)
		    tftp_server_ip = (192 << 24) | (168 << 16) | (1 << 8) | 169;
	    
	    // Use broadcast MAC - will be replaced after ARP resolution
	    uint8_t tftp_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	    
	    tftp_get("test.bin", tftp_server_ip, tftp_mac, 
	             download_buffer, download_buffer_size);
	}
	
	// Execute downloaded code after TFTP completes
	if (tftp_state == TFTP_STATE_COMPLETE) {
	    uart_puts("\n*** Executing downloaded code at 0x2000 ***\n\n");
	    
	    // Cast to function pointer and call
	    void (*downloaded_program)(void) = (void (*)(void))0x2000;
	    downloaded_program();
	    
	    // If we return, halt
	    uart_puts("\n*** Downloaded program returned ***\n");
	    while (1) { }
	}
    }
    
    udp_send("BOOTME", 6);
    uart_puts("Goodbye, cruel world\n");
}
