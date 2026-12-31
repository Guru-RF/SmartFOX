// Host tests only: see ip_addr.h. A received message is a chain of buffers, as
// on the fox; what is sent goes to the test.
#pragma once
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct pbuf {
  struct pbuf *next;
  void *payload;
  u16_t tot_len, len;
};
typedef enum { PBUF_TRANSPORT } pbuf_layer;
typedef enum { PBUF_RAM } pbuf_type;
struct pbuf *pbuf_alloc(pbuf_layer layer, u16_t len, pbuf_type type);
uint8_t pbuf_free(struct pbuf *p);
u16_t pbuf_copy_partial(const struct pbuf *p, void *to, u16_t len, u16_t offset);

struct udp_pcb;
typedef void (*udp_recv_fn)(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port);
struct udp_pcb *udp_new(void);
void udp_remove(struct udp_pcb *pcb);
void udp_recv(struct udp_pcb *pcb, udp_recv_fn fn, void *arg);
err_t udp_bind(struct udp_pcb *pcb, const ip_addr_t *ip, u16_t port);
void udp_bind_netif(struct udp_pcb *pcb, const struct netif *netif);
err_t udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *to, u16_t port);
#ifdef __cplusplus
}
#endif
