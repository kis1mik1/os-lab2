#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "proclaunch.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static const char *const tricky_arguments[] = {
    "hello \"big\" world\\",
    "",
    "C:\\my dir\\file.txt",
    "say \"hi\"",
    "a\\\\\"b",
    "C:\\my dir\\\\",
    "tab\tinside"
};

enum { tricky_count = sizeof tricky_arguments / sizeof tricky_arguments[0] };

static void sleep_ms(int milliseconds)
{
#ifdef _WIN32
    Sleep((DWORD)milliseconds);
#else
    struct timespec delay = {milliseconds / 1000, (milliseconds % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) == -1 && errno == EINTR) {
    }
#endif
}

static int parse_number(const char *text, int *number)
{
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || value < 0 || value > INT_MAX) {
        return -1;
    }

    *number = (int)value;
    return 0;
}

static int run_child(int argc, char *argv[])
{
    int exit_code;
    int milliseconds;
    if (argc < 4 || parse_number(argv[2], &exit_code) == -1
        || parse_number(argv[3], &milliseconds) == -1) {
        return 2;
    }

    if (argc > 4) {
        if (argc != 5 + tricky_count || strcmp(argv[4], "--check-args") != 0) {
            return 2;
        }
        for (int i = 0; i < tricky_count; ++i) {
            if (strcmp(argv[5 + i], tricky_arguments[i]) != 0) {
                fprintf(stderr, "Ребёнок получил искажённый аргумент №%d\n", i + 1);
                return 1;
            }
        }
    }

    sleep_ms(milliseconds);
    return exit_code;
}

static int expected_exit_code(int code)
{
#ifdef _WIN32
    return code;
#else
    return code % 256;
#endif
}

static int start_and_wait(const char *const arguments[], int *exit_code)
{
    pl_process process;
    if (pl_start(arguments, &process) == -1) {
        return -1;
    }
    return pl_wait(&process, exit_code);
}

static int test_background(const char *self)
{
    const char *arguments[] = {self, "--child", "42", "1000", NULL};
    pl_process process;
    if (pl_start(arguments, &process) == -1) {
        return 0;
    }

    int iterations = 0;
    int exit_code;
    int status;
    while ((status = pl_poll(&process, &exit_code)) == 0) {
        printf("  Родитель работает. Итерация %d, ребёнок ещё запущен.\n", ++iterations);
        fflush(stdout);
        sleep_ms(100);
    }
    if (status == -1) {
        pl_wait(&process, &exit_code);
        return 0;
    }

    printf("  Ребёнок завершился с кодом %d.\n", exit_code);
    return iterations > 3 && exit_code == 42;
}

static int test_wait(const char *self)
{
    const char *arguments[] = {self, "--child", "7", "300", NULL};
    int exit_code;
    return start_and_wait(arguments, &exit_code) == 0 && exit_code == 7;
}

static int test_arguments(const char *self)
{
    const char *arguments[6 + tricky_count] = {self, "--child", "0", "0", "--check-args"};
    for (int i = 0; i < tricky_count; ++i) {
        arguments[5 + i] = tricky_arguments[i];
    }

    int exit_code;
    return start_and_wait(arguments, &exit_code) == 0 && exit_code == 0;
}

static int test_missing_program(const char *self)
{
    (void)self;
    const char *arguments[] = {"no_such_program_12345", NULL};
    pl_process process;
    if (pl_start(arguments, &process) == -1) {
        return 1;
    }

    int exit_code;
    pl_wait(&process, &exit_code);
    return 0;
}

static int test_exit_code(const char *self)
{
    const char *arguments[] = {self, "--child", "300", "0", NULL};
    int exit_code;
    if (start_and_wait(arguments, &exit_code) == -1) {
        return 0;
    }

    printf("  Запрошенный код 300, полученный код %d.\n", exit_code);
    return exit_code == expected_exit_code(300);
}

static int run_demo(const char *self, const char *code)
{
    int requested;
    if (parse_number(code, &requested) == -1) {
        fprintf(stderr, "Код завершения должен быть целым числом от 0 до %d.\n", INT_MAX);
        return 2;
    }

    const char *arguments[] = {self, "--child", code, "300", NULL};
    int exit_code;
    if (start_and_wait(arguments, &exit_code) == -1) {
        fprintf(stderr, "Не удалось запустить ребёнка или получить его статус.\n");
        return 1;
    }

    printf("Запрошенный код %d, полученный код %d.\n", requested, exit_code);
    return exit_code == expected_exit_code(requested) ? 0 : 1;
}

int main(int argc, char *argv[])
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    if (argc >= 2 && strcmp(argv[1], "--child") == 0) {
        return run_child(argc, argv);
    }
    if (argc > 1 && (argc != 3 || strcmp(argv[1], "--demo") != 0)) {
        fprintf(stderr, "Использование: proctest [--demo КОД]\n");
        return 2;
    }

    const char *self = argv[0];
#ifdef _WIN32
    char executable[32768];
    DWORD length = GetModuleFileNameA(NULL, executable, sizeof executable);
    if (length == 0 || length >= sizeof executable) {
        fprintf(stderr, "Не удалось определить путь к proctest.exe.\n");
        return 1;
    }
    self = executable;
#endif

    if (argc == 3) {
        return run_demo(self, argv[2]);
    }

    const struct {
        const char *name;
        int (*run)(const char *self);
    } tests[] = {
        {"Фоновый запуск", test_background},
        {"Ожидание завершения", test_wait},
        {"Передача сложных аргументов", test_arguments},
        {"Несуществующая программа", test_missing_program},
        {"Различие кодов завершения", test_exit_code}
    };

    size_t passed = 0;
    size_t total = sizeof tests / sizeof tests[0];
    for (size_t i = 0; i < total; ++i) {
        int success = tests[i].run(self);
        printf("%s %zu. %s\n", success ? "[ OK ]" : "[FAIL]", i + 1, tests[i].name);
        passed += (size_t)success;
    }

    printf("Пройдено тестов: %zu из %zu.\n", passed, total);
    return passed == total ? 0 : 1;
}
