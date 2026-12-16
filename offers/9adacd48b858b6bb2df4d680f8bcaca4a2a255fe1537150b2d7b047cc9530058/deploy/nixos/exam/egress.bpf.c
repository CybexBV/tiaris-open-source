/* SPDX-License-Identifier: GPL-2.0-only
 * cgroup_skb egress filter for the exam account's user slice. Independent of
 * nftables: if that table is flushed or reloaded, sockets in the slice still
 * reach nothing but TCP 127.0.0.1:PROXY_PORT (no CUPS, resolved stub, other
 * loopback ports, IPv6 or UDP). PROXY_PORT 0 (no managed browser) drops all
 * IP egress. cgroup_skb data begins at the network header. */
#include <linux/bpf.h>
#include <linux/if_ether.h>
#include <linux/in.h>
#include <linux/ip.h>
#include <linux/tcp.h>
#include <bpf/bpf_endian.h>
#include <bpf/bpf_helpers.h>

#if defined(CONNECT_FAMILY)
/* Reject forbidden connects before TCP sends a SYN. Compile the same
 * reviewed source for each socket hook; the packet program below still
 * fences sockets opened before these hooks were attached. */
#if CONNECT_FAMILY == 4
SEC("cgroup/connect4")
int exam_connect4(struct bpf_sock_addr *socket) {
  return PROXY_PORT != 0 && socket->protocol == IPPROTO_TCP
    && socket->user_ip4 == bpf_htonl(0x7f000001)
    && socket->user_port == bpf_htons(PROXY_PORT);
}
#elif CONNECT_FAMILY == 6
SEC("cgroup/connect6")
int exam_connect6(struct bpf_sock_addr *socket) {
  (void) socket;
  return 0;
}
#else
#error CONNECT_FAMILY must be 4 or 6
#endif
#else
SEC("cgroup_skb/egress")
int exam_egress(struct __sk_buff *skb) {
  struct iphdr ip;
  struct tcphdr tcp;
  if (PROXY_PORT == 0 || skb->protocol != bpf_htons(ETH_P_IP)) return 0;
  if (bpf_skb_load_bytes(skb, 0, &ip, sizeof ip)) return 0;
  if (ip.version != 4 || ip.ihl < 5 || ip.protocol != IPPROTO_TCP
      || ip.daddr != bpf_htonl(0x7f000001) || (ip.frag_off & bpf_htons(0x3fff))) return 0;
  if (bpf_skb_load_bytes(skb, ip.ihl * 4, &tcp, sizeof tcp)) return 0;
  return tcp.dest == bpf_htons(PROXY_PORT);
}
#endif

char LICENSE[] SEC("license") = "GPL";
