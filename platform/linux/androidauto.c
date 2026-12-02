#define _DEFAULT_SOURCE
#include "linux_demo.h"
#include "rtaa/linux_socket.h"
#include "rtaa/receiver.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/platform_util.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct
{
    uint8_t cert[16385], key[16385], ca[16385];
} pem_files;

static void *allocate(void *context, size_t size)
{
    (void)context;
    return calloc(1, size);
}

static void release(void *context, void *memory)
{
    (void)context;
    free(memory);
}

static int random_bytes(void *context, uint8_t *output, size_t size)
{
    (void)context;
    while (size)
    {
        ssize_t count = getrandom(output, size, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        size -= (size_t)count;
        output += count;
    }
    return 0;
}

static int start_video(void *context, rtaa_role role, uint32_t rate, uint8_t channels, uint8_t bits)
{
    (void)context;
    (void)rate;
    (void)channels;
    (void)bits;
    return role == RTAA_VIDEO ? RTAA_OK : RTAA_ENOTSUP;
}

static int write_video(void *context, rtaa_role role, const uint8_t *bytes, size_t size, uint64_t timestamp)
{
    (void)role;
    (void)timestamp;
    rtaa_transport *transport = context;
    uint64_t deadline = transport->now_ms(transport->ctx) + 1000;
    while (size && !demo_stop)
    {
        uint64_t now = transport->now_ms(transport->ctx);
        if (now >= deadline)
            return RTAA_ETIMEOUT;
        struct pollfd output = { .fd = STDOUT_FILENO, .events = POLLOUT };
        int ready = poll(&output, 1, (int)(deadline - now));
        if (ready == 0)
            return RTAA_ETIMEOUT;
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0 || !(output.revents & POLLOUT))
            return RTAA_EIO;
        ssize_t count = write(STDOUT_FILENO, bytes, size);
        if (count < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (count <= 0)
            return RTAA_EIO;
        bytes += count;
        size -= (size_t)count;
    }
    return size ? RTAA_ECANCEL : RTAA_OK;
}

static void stop_video(void *context, rtaa_role role)
{
    (void)context;
    (void)role;
}

static int video_focus(void *context, bool focused)
{
    (void)context;
    fprintf(stderr, "Android Auto video focus %s\n", focused ? "projected" : "released");
    return RTAA_OK;
}

static int connect_local(unsigned port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(port),
                                   .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
        return fd;
    if (errno == EINPROGRESS)
    {
        struct pollfd pending = { .fd = fd, .events = POLLOUT };
        int error;
        socklen_t length = sizeof(error);
        if (poll(&pending, 1, 3000) > 0 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) && !error)
            return fd;
    }
    close(fd);
    return -1;
}

int demo_androidauto_receive(unsigned port, const char *route, const char *cert, const char *key,
                             const char *ca, const char *hostname)
{
    struct stat output;
    int flags = fcntl(STDOUT_FILENO, F_GETFL);
    if (flags < 0 || fstat(STDOUT_FILENO, &output) || (!S_ISREG(output.st_mode) && !S_ISFIFO(output.st_mode)))
    {
        fprintf(stderr, "Android Auto requires a file or decoder pipe on stdout\n");
        return 2;
    }
    pem_files *files = calloc(1, sizeof(*files));
    if (!files)
        return 1;
    rtaa_receiver_config config = {
        .memory = { NULL, allocate, release }, .geometry = {1280, 720, 0, 0, 0, 0, 1280, 720},
        .name = "Linux Projection", .manufacturer = "Luban", .model = "Linux video receiver",
        .io_timeout_ms = 100, .heartbeat_ms = 2000, .session_timeout_ms = 10000,
        .memory_limit = 1024 * 1024, .channels = { [RTAA_VIDEO] = {1, 512 * 1024} },
        .sink = { .start = start_video, .data = write_video, .stop = stop_video, .video_focus = video_focus },
    };
    config.sink.ctx = &config.transport;
    config.tls = (rtaa_tls_config){ .memory = config.memory, .certificate = files->cert,
        .private_key = files->key, .ca = files->ca, .random = random_bytes, .hostname = hostname };
    rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    rtaa_receiver *receiver = NULL;
    int result = RTAA_ESECURITY;
    if (demo_load_credential(cert, files->cert, sizeof(files->cert)-1, &config.tls.certificate_size, false) ||
        demo_load_credential(key, files->key, sizeof(files->key)-1, &config.tls.private_key_size, true) ||
        demo_load_credential(ca, files->ca, sizeof(files->ca)-1, &config.tls.ca_size, false))
    {
        fprintf(stderr, "Android Auto could not load the PEM identity or trust anchor\n");
        goto done;
    }
    ++config.tls.certificate_size;
    ++config.tls.private_key_size;
    ++config.tls.ca_size;
    result = RTAA_EIO;
    if (route)
    {
#ifdef CARPLAY_USB
        result = demo_androidauto_usb_open(route, &config.transport);
#else
        result = RTAA_ENOTSUP;
#endif
    }
    else
    {
        int fd = connect_local(port);
        if (fd >= 0)
        {
            result = rtaa_linux_socket_adopt(&owner, fd, &config.transport);
            if (result)
                close(fd);
        }
    }
    if (result)
    {
        fprintf(stderr, "Android Auto could not open the selected transport\n");
        goto done;
    }
    if (fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        result = RTAA_EIO;
        goto done;
    }
    result = rtaa_receiver_create(&config, &receiver);
    if (!result)
        result = rtaa_receiver_start(receiver);
    while (result >= 0 && !demo_stop && rtaa_receiver_state(receiver) != RTAA_CLOSED)
        result = rtaa_receiver_poll(receiver);
    fcntl(STDOUT_FILENO, F_SETFL, flags);
done:
    if (receiver)
        rtaa_receiver_destroy(receiver);
    else if (config.transport.close)
        config.transport.close(config.transport.ctx);
    mbedtls_platform_zeroize(files, sizeof(*files));
    free(files);
    if (result < 0)
        fprintf(stderr, "Android Auto session error %d\n", result);
    return result < 0 ? 1 : 0;
}
