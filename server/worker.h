#ifndef WORKER_H
#define WORKER_H

void *client_worker_thread(void *arg);
void *timer_broadcaster_thread(void *arg);

#endif
