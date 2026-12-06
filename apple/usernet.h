#ifndef __USERNET_H
#define __USERNET_H

#include <stdint.h>
#include "unbackend.h"

/* UserNet is a small user-mode network for W5100 MAC-RAW mode. In MAC-RAW the
 * Apple runs its own TCP/IP stack and emits whole Ethernet frames; there is no
 * real network behind the emulator, so this synthesizes one. It answers the
 * Apple's ARP, ICMP echo, and DHCP locally, presenting a QEMU-style virtual LAN
 * (client 10.0.2.15, gateway/services 10.0.2.2, DNS 10.0.2.3), and NATs the
 * Apple's outbound TCP and UDP to ordinary host sockets: a TCP connection is
 * spliced (we are the Apple's TCP peer, a host socket is the real peer), and
 * UDP datagrams are relayed, with DNS rewritten to a real resolver.
 *
 * No host privileges and no real interface are needed.
 */

#define USERNET_MAXFRAME 1522   // one Ethernet frame (with a little VLAN margin)
#define USERNET_QUEUE    32     // frames buffered toward the Apple
#define USERNET_FLOWS    32     // concurrent NAT flows (TCP + UDP)
#define USERNET_FWDS     4      // host->guest port-forward listeners
#define USERNET_TCP_MSS  1460

// A host->guest port forward: a host TCP listener whose connections are spliced
// to the Apple acting as a server (QEMU hostfwd). Configured via the env var
// AIIE_USERNET_HOSTFWD, e.g. "8080:80" (host 127.0.0.1:8080 -> Apple :80).
struct UnFwd {
  int      lfd;         // host listening socket, -1 when unused
  uint16_t applePort;   // the Apple server port to forward to
};

// NAT flow: one Apple<->host conversation.
struct UnFlow {
  bool     used;
  uint8_t  proto;          // 6 TCP, 17 UDP
  uint8_t  appleIp[4];
  uint16_t applePort;
  uint8_t  dstIp[4];       // as the Apple addressed it (10.0.2.3 for DNS)
  uint16_t dstPort;
  uint8_t  realIp[4];      // where we actually send (resolver for DNS)
  int      fd;             // host socket
  // TCP splice state
  uint8_t  state;          // UN_TCP_*
  uint32_t rcvNext;        // next seq expected from the Apple (our ACK value)
  uint32_t sndNext;        // next seq we will send to the Apple
  uint32_t sndUna;         // oldest unacked seq (last ACK from the Apple)
  uint16_t appleWin;       // the Apple's advertised receive window
  bool     finRcvd;        // Apple sent FIN
  bool     finSent;        // we sent FIN toward the Apple
  bool     inbound;        // host->guest forward (the Apple is the server)
  uint32_t lastActive;     // ms, for idle timeout
};

// Parse a dotted network address ("10.0.2.0" / "192.168.5.0") into 4 octets.
// Returns true and fills out[] on success; on any malformed input out is left
// untouched. Shared so each platform can turn its BIOS subnet string into the
// byte form UserNet::setSubnet wants.
bool unParseSubnet(const char *s, uint8_t out[4]);

class UserNet {
 public:
  // debug enables frame tracing; hostfwd is the "hp:ap[,hp:ap...]" forward
  // config (may be NULL). natNet is the /24 network base (4 bytes, e.g.
  // {10,0,2,0}); NULL selects the 10.0.2.0 default. All are supplied by the
  // platform (SDL reads env vars / BIOS globals; the Teensy passes BIOS globals)
  // so this class needs no getenv.
  UserNet(UnBackend *backend, bool debug, const char *hostfwd,
          const uint8_t *natNet = nullptr);
  ~UserNet();
  void reset();

  // Set the virtual LAN's /24 network from a network base (octets 0-2 used;
  // NULL = 10.0.2.0). Derives the gateway (.2), advertised DNS (.3), and the
  // Apple's DHCP address (.15). Safe to call live: existing flows keep the IPs
  // they captured; the Apple picks up the new subnet on its next DHCP.
  void setSubnet(const uint8_t *natNet);

  // One outbound Ethernet frame from the Apple. May enqueue reply frames.
  void fromApple(const uint8_t *frame, uint16_t len);
  // Hand one queued frame to the Apple. Returns its length, 0 if none is
  // waiting, or NEGATIVE if the head frame is longer than maxLen: the frame
  // stays queued and -(return) is the size a buffer would need. It is never
  // truncated, because half an Ethernet frame is not a smaller frame, it is a
  // corrupt one, and a spliced TCP flow cannot recover from losing it (see
  // dropFrame).
  int toApple(uint8_t *buf, uint16_t maxLen);
  // Discard the head frame. For a caller whose receive buffer can never be
  // large enough for it, which is what real hardware does at the wire when a
  // frame will not fit; without it that frame blocks every one behind it.
  void dropFrame();
  // Service host sockets: pull inbound data/close, complete connects, time out.
  void tick();

  // Diagnostics for the on-screen network readout. debugTcpFlow reports the first
  // active TCP flow (its state, the Apple's advertised window, and bytes we have
  // sent it but it has not ACKed); debugQueueDepth is the toApple frame-queue
  // depth. debugBytes returns cumulative payload forwarded to the host (requests)
  // and delivered toward the Apple (responses). Together these show which gate a
  // stalled MAC-RAW transfer is stuck behind.
  bool debugTcpFlow(uint8_t &state, uint32_t &appleWin, uint32_t &inflight) const;
  uint8_t debugQueueDepth() const;
  void debugBytes(uint32_t &toHost, uint32_t &toApple) const;
  // The most recent TCP flow's state / Apple window / unACKed-inflight latched at
  // the instant it closed -- these survive the flow being torn down, so a
  // fast-failing transfer is still readable. If inflight>=win at close, the Apple's
  // window was shut (it stopped ACKing); if inflight<win, the window was open and
  // the stall was upstream (the backend stopped delivering).
  void debugLastClose(uint8_t &state, uint32_t &win, uint32_t &inflight) const;
  // Close the current host listeners and re-open per a new config. Live: lets the
  // BIOS change the forward list and have it take effect without a VM restart.
  void reconfigureForwards(const char *hostfwd);

 private:
  // link-layer / local services
  void handleArp(const uint8_t *f, uint16_t len);
  void handleIp(const uint8_t *f, uint16_t len);
  void handleIcmp(const uint8_t *f, uint16_t len, const uint8_t *ipHdr);
  void handleUdp(const uint8_t *f, uint16_t len, const uint8_t *ipHdr);
  void handleTcp(const uint8_t *f, uint16_t len, const uint8_t *ipHdr);
  void handleDhcp(const uint8_t *udpPayload, uint16_t plen);

  // virtual-LAN address tests (depend on the configured subnet)
  bool inSubnet(const uint8_t *ip) const;
  bool isOurIp(const uint8_t *ip) const;
  void mapRealIp(const uint8_t *dip, uint8_t *realIp) const;

  // NAT flow management + host I/O
  UnFlow *findFlow(uint8_t proto, const uint8_t *aip, uint16_t aport,
                   const uint8_t *dip, uint16_t dport);
  UnFlow *allocFlow();
  void    closeFlow(UnFlow *f);
  void    serviceTcp(UnFlow *f);
  void    serviceUdp(UnFlow *f);

  // host->guest port forwarding (the Apple as a server)
  void    setupListeners(const char *hostfwd);
  void    acceptInbound();
  void    appleServerIp(uint8_t out[4]) const;
  uint32_t nowSecs();      // platform clock, via the backend

  // frame builders (toward the Apple)
  void queueFrame(const uint8_t *frame, uint16_t len);
  bool queueHasRoom() const;
  uint16_t ethHeader(uint8_t *out, const uint8_t *dstMac, uint16_t ethertype);
  void sendTcp(UnFlow *f, uint8_t flags, const uint8_t *data, uint16_t dlen);
  void sendUdpToApple(const uint8_t *srcIp, uint16_t srcPort,
                      const uint8_t *dstIp, uint16_t dstPort,
                      const uint8_t *data, uint16_t dlen);

  UnBackend *backend;      // host-network operations (BSD sockets or ESP link)

  // The virtual LAN's addresses, derived from the configured /24 (see setSubnet).
  uint8_t  clientIp[4];    // the Apple's DHCP address (X.Y.Z.15)
  uint8_t  gwIp[4];        // gateway + DHCP server + host services (X.Y.Z.2)
  uint8_t  dnsIp[4];       // advertised resolver (X.Y.Z.3)

  uint8_t  appleMac[6];
  bool     haveAppleMac;
  uint8_t  appleIp[4];     // the Apple's IP, learned from its outbound frames
  bool     haveAppleIp;
  bool     dbg;            // trace frames when AIIE_USERNET_DEBUG is set
  uint32_t isnCounter;     // hands out TCP initial sequence numbers
  uint16_t inbEphem;       // next synthetic client port for inbound connections
  uint16_t acceptWait;     // tick()s until we look for new connections again

  UnFlow   flows[USERNET_FLOWS];
  UnFwd    fwds[USERNET_FWDS];

  // Ring of frames waiting for the Apple to pull.
  uint8_t  q[USERNET_QUEUE][USERNET_MAXFRAME];
  uint16_t qlen[USERNET_QUEUE];
  uint8_t  qHead, qTail;

  // Cumulative diagnostic byte counters (session lifetime; see debugBytes).
  uint32_t dbgToHost;    // TCP payload forwarded to a host socket (the request)
  uint32_t dbgToApple;   // TCP payload delivered toward the Apple (the response)
  // Latched state of the last TCP flow at close (see debugLastClose).
  uint8_t  dbgLastState;
  uint32_t dbgLastWin;
  uint32_t dbgLastInflight;
};

#endif
