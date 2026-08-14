#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define INPUT_SIZE 4096U
#define RESPONSE_SIZE 65536U

static int read_exact(int fd, void *buffer, size_t length)
{
    unsigned char *cursor = buffer;
    size_t total = 0;

    while (total < length) {
        ssize_t received = recv(
            fd,
            cursor + total,
            length - total,
            0);

        if (received == 0) {
            return total == 0 ? 0 : -1;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        total += (size_t)received;
    }

    return 1;
}

static int write_all(int fd, const void *buffer, size_t length)
{
    const unsigned char *cursor = buffer;
    size_t total = 0;

    while (total < length) {
        ssize_t sent = send(
            fd,
            cursor + total,
            length - total,
            MSG_NOSIGNAL);

        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (sent == 0) {
            return -1;
        }

        total += (size_t)sent;
    }

    return 0;
}

static int send_command(int fd, const char *command, size_t length)
{
    if (length == 0 || length > UINT32_MAX) {
        errno = EMSGSIZE;
        return -1;
    }

    uint32_t network_length = htonl((uint32_t)length);

    if (write_all(
            fd,
            &network_length,
            sizeof(network_length)) != 0) {
        return -1;
    }

    return write_all(fd, command, length);
}

static int receive_response(
    int fd,
    char *response,
    size_t capacity)
{
    uint32_t network_length;

    int result = read_exact(
        fd,
        &network_length,
        sizeof(network_length));

    if (result <= 0) {
        return result;
    }

    uint32_t response_length = ntohl(network_length);

    if ((uint64_t)response_length >= (uint64_t)capacity) {
        errno = EMSGSIZE;
        return -1;
    }

    if (response_length > 0) {
        result = read_exact(
            fd,
            response,
            (size_t)response_length);

        if (result <= 0) {
            return -1;
        }
    }

    response[response_length] = '\0';

    return 1;
}

static int parse_port(const char *text, uint16_t *port)
{
    char *end = NULL;

    errno = 0;

    unsigned long value = strtoul(text, &end, 10);

    if (errno != 0 ||
        end == text ||
        *end != '\0' ||
        value == 0 ||
        value > UINT16_MAX) {
        errno = EINVAL;
        return -1;
    }

    *port = (uint16_t)value;

    return 0;
}

static int str_cli(FILE *input_stream, int socket_fd)
{
    printf("Connected successfully!\n");

    char input[INPUT_SIZE];
    char returned[RESPONSE_SIZE];

    while (fgets(input, sizeof(input), input_stream) != NULL) {
        size_t length = strlen(input);

        if (length > 0 && input[length - 1U] == '\n') {
            input[--length] = '\0';
        } else if (
            length == sizeof(input) - 1U &&
            !feof(input_stream)) {
            int ch;

            do {
                ch = fgetc(input_stream);
            } while (ch != '\n' && ch != EOF);

            fprintf(
                stderr,
                "Command is too long. Maximum length is %u bytes.\n",
                INPUT_SIZE - 2U);

            continue;
        }

        if (length == 0) {
            continue;
        }

        if (send_command(socket_fd, input, length) != 0) {
            perror("send");
            return -1;
        }

        int receive_result = receive_response(
            socket_fd,
            returned,
            sizeof(returned));

        if (receive_result == 0) {
            fprintf(
                stderr,
                "Server closed the connection.\n");

            return 0;
        }

        if (receive_result < 0) {
            perror("recv");
            return -1;
        }

        if (fputs(returned, stdout) == EOF) {
            perror("stdout");
            return -1;
        }

        if (strcmp(input, "disconnect") == 0) {
            return 0;
        }
    }

    if (ferror(input_stream)) {
        perror("stdin");
        return -1;
    }

    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(
            stderr,
            "Usage: %s <IPv4 address> <port>\n",
            argv[0]);

        return EXIT_FAILURE;
    }

    uint16_t port;

    if (parse_port(argv[2], &port) != 0) {
        fprintf(stderr, "Invalid port: %s\n", argv[2]);
        return EXIT_FAILURE;
    }

    struct sockaddr_in server_address = {0};

    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(port);

    int address_result = inet_pton(
        AF_INET,
        argv[1],
        &server_address.sin_addr);

    if (address_result == 0) {
        fprintf(
            stderr,
            "Invalid IPv4 address: %s\n",
            argv[1]);

        return EXIT_FAILURE;
    }

    if (address_result < 0) {
        perror("inet_pton");
        return EXIT_FAILURE;
    }

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (socket_fd < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    if (connect(
            socket_fd,
            (struct sockaddr *)&server_address,
            sizeof(server_address)) != 0) {
        perror("connect");
        close(socket_fd);

        return EXIT_FAILURE;
    }

    int result = str_cli(stdin, socket_fd);

    if (close(socket_fd) != 0 && result == 0) {
        perror("close");
        result = -1;
    }

    return result == 0
        ? EXIT_SUCCESS
        : EXIT_FAILURE;
}