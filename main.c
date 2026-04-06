#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <fcntl.h>
#include <errno.h>
#include <csse2310a3.h>

#define BUFFER_SIZE 1024
#define MESSAGE_SIZE 1025 // BUFFER_SIZE + 1 for '\0'
#define MAX_PROCESSES 64
#define EXIT_STATUS_EXEC_FAIL 88
#define EXIT_STATUS_FILE_FAIL 89
#define EXIT_STATUS_GENERAL_FAIL 1
#define SEND_MESSAGE_START_INDEX 2
#define COMMA_SPACE_LENGTH 2
#define MIN_TOKENS_PIPELINE 3
#define MIN_TOKENS_SEND 3
#define MIN_TOKENS_JOB 2
#define PIPE_READ 0
#define PIPE_WRITE 1
#define PIPE_ENDS 2
#define WAIT_CHILD_TIMEOUT_SEC 1

bool sigIntFlag = false;

// stores information about child process
typedef struct {
    pid_t pid; // process ID of child
    int fileDescStdin; // file descriptor for stdin redirection
    int fileDescStdout; // file descriptor for stdout redirection
    int fileDescStderr; // file descriptor for stderr redirection
    char* command; // command name executed by process
    char* args; // full argument string for displaying / logging
} ChildProcess;

/* handle_sigint()
 * ---------------
 * Signal handler for SIGINT (ctrl + C) interrupts. Sets global flag when
 * interrupt signal received
 */
void handle_sigint()
{
    sigIntFlag = true;
}

/* print_help_summary()
 * --------------------
 * Displays help information for all shell commands, showing available commands,
 * redirection syntax, and job file format
 */
void print_help_summary()
{
    printf("Available commands:\n");
    printf("help - Show this help message\n");
    printf("exit - Exit the shell\n");
    printf("run <program> [args and redirections] - Start a process\n");
    printf("list - List currently running processes\n");
    printf("send <PID> <message> - Send a message to a process\n");
    printf("read <PID> - Read output from a process\n");
    printf("signal <PID> <signal> - Send a signal to a process\n");
    printf("pipeline \"<program> [args]\" \"<program> [args]\" ... - Create "
           "a pipeline of processes\n");
    printf("job <filename> - Execute commands from a job file\n");
    printf("reset - Kill all processes and free memory\n");
    printf("\n");
    printf("File redirection (for run command):\n");
    printf("> file - Redirect stdout to file (overwrite)\n");
    printf(">> file - Redirect stdout to file (append)\n");
    printf("< file - Redirect stdin from file\n");
    printf("2> file - Redirect stderr to file\n");
    printf("&> file - Redirect both stdout and stderr to file\n");
    printf("\n");
    printf("Job file format:\n");
    printf("One command per line\n");
    printf("Lines beginning with # and blank lines are skipped\n");
    printf("Supports all shell commands and redirection\n");
}

/* cleanup_process()
 * -----------------
 * Cleans up resources for child process by closing file descriptors and freeing
 * memory
 *
 * process: pointer to ChildProcess struct to clean up
 */
void cleanup_process(ChildProcess* process)
{
    if (process == NULL) {
        return;
    }

    if (process->fileDescStdin != -1) {
        close(process->fileDescStdin);
        process->fileDescStdin = -1;
    }

    if (process->fileDescStdout != -1) {
        close(process->fileDescStdout);
        process->fileDescStdout = -1;
    }
    if (process->fileDescStderr != -1) {
        close(process->fileDescStderr);
        process->fileDescStderr = -1;
    }

    if (process->command) {
        free(process->command);
        process->command = NULL;
    }
    if (process->args) {
        free(process->args);
        process->args = NULL;
    }
}

/* print_pipe_output()
 * -------------------
 * Reads and prints output from pipe file descriptor with descriptive label
 *
 * pipeFd: file descriptor of pipe to read from
 * label: name of pipe file descriptor to print before outputting
 */
void print_pipe_output(int pipeFd, const char* label)
{
    if (pipeFd == -1) {
        return;
    }

    int originalFlags = fcntl(pipeFd, F_GETFL);
    // make read non-blocking to avoid hanging if pipe never closes
    fcntl(pipeFd, F_SETFL, originalFlags | O_NONBLOCK);

    char buffer[BUFFER_SIZE];
    ssize_t bytesRead;
    bool printed = false;

    while ((bytesRead = read(pipeFd, buffer, sizeof(buffer) - 1)) > 0) {
        buffer[bytesRead] = '\0';

        // only print label once
        if (!printed) {
            printf("%s:\n", label);
            printed = true;
        }

        printf("%s", buffer);
    }

    // restore original blocking behaviour
    fcntl(pipeFd, F_SETFL, originalFlags);
}

/* check_children()
 * ----------------
 * Checks for and handles terminated child processes, cleaning up their
 * resources
 *
 * processes: pointer to ChildProcess struct tracking all active child processes
 * numProcesses: pointer to current count of active processes
 */
void check_children(ChildProcess* processes, int* numProcesses)
{
    int status;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < *numProcesses; i++) {
            if (processes[i].pid == pid) {
                printf("Process (PID %d) has terminated ", pid);
                if (WIFEXITED(status)) {
                    printf("with exit code %d\n", WEXITSTATUS(status));
                } else if (WIFSIGNALED(status)) {
                    printf("by signal %d\n", WTERMSIG(status));
                }

                print_pipe_output(processes[i].fileDescStdout, "Final stdout");
                print_pipe_output(processes[i].fileDescStderr, "Final stderr");

                cleanup_process(&processes[i]);

                // remove process entry
                for (int j = i; j < *numProcesses - 1; j++) {
                    processes[j] = processes[j + 1];
                }

                (*numProcesses)--;
                break;
            }
        }
    }
}

/* parse_redirection()
 * -------------------
 * Parses input and output file redirections from command line arguments
 *
 * argv: array of command line argument strings
 * argc: number of command line arguments
 * inputFile: pointer to store input redirection filename
 * outputFile: pointer to store output redirection filename
 * numRedirections: pointer to store count of redirections found
 *
 * Returns: true if redirections parsed successfully, otherwise false
 */
bool parse_redirections(char** argv, int argc, const char** inputFile,
        const char** outputFile, int* numRedirections)
{
    *inputFile = NULL;
    *outputFile = NULL;
    *numRedirections = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "<") == 0) {
            if (*inputFile != NULL) {
                fprintf(stderr, "Redirection parsing failed\n");
                return false;
            }
            if (i + 1 >= argc) {
                fprintf(stderr, "Redirection \"<\" missing filename\n");
                fprintf(stderr, "Redirection parsing failed\n");
                return false;
            }
            *inputFile = argv[i + 1];
            (*numRedirections)++;
            i++; // skip filename

        } else if (strcmp(argv[i], ">") == 0) {
            if (*outputFile != NULL) {
                fprintf(stderr, "Redirection parsing failed\n");
                return false;
            }
            if (i + 1 >= argc) {
                fprintf(stderr, "Redirection \">\" missing filename\n");
                fprintf(stderr, "Redirection parsing failed\n");
                return false;
            }
            *outputFile = argv[i + 1];
            (*numRedirections)++;
            i++; // skip filename
        }
    }

    return true;
}

/* build exec_args()
 * -----------------
 * Builds executable arguments array through filterting out redirection tokens
 *
 * argv: array of command line argument strings
 * argc: number of command line arguments
 * execArgs: destination array for filtered executable arguments
 */
static void build_exec_args(char** argv, int argc, char** execArgs)
{
    int execIndex = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "<") == 0 || strcmp(argv[i], ">") == 0) {
            i++; // skip filename
            continue;
        }
        execArgs[execIndex++] = argv[i];
    }

    execArgs[execIndex] = NULL; // null terminate for execvp
}

/* create_process_pipes()
 * ----------------------
 * Creates pipes for stdin, stdout, stderr communication with child process
 *
 * pipeStdin: pointer to int array for stdin pipe file descriptors
 * pipeStdout: pointer to int array for stdout pipe file descriptors
 * pipeStderr: pointer to int array for stderr pipe file descriptors
 *
 * Returns: true if all pipes created successfully, otherwise false
 */
bool create_process_pipes(int* pipeStdin, int* pipeStdout, int* pipeStderr)
{
    if (pipe(pipeStdin) == -1 || pipe(pipeStdout) == -1
            || pipe(pipeStderr) == -1) {
        perror("fail creating pipes");
        return false;
    }
    return true;
}

/* setup_run_parent_pipes()
 * ------------------------
 * Configures parent pipe ends of the stdin, stdout, and stderr pipes used by
 * run_command(), closing child ends and setting non-blocking mode
 *
 * pipeStdin: array containing file descriptors for stdin pipe
 * pipeStdout: array containing file descriptors for stdout pipe
 * pipeStderr: array containing file descriptors for stderr pipe
 */
void setup_run_parent_pipes(int pipeStdin[PIPE_ENDS], int pipeStdout[PIPE_ENDS],
        int pipeStderr[PIPE_ENDS])
{
    // close child ends of pipes
    close(pipeStdin[PIPE_READ]);
    close(pipeStdout[PIPE_WRITE]);
    close(pipeStderr[PIPE_WRITE]);

    // make pipes non-blocking
    fcntl(pipeStdin[PIPE_WRITE], F_SETFL, O_NONBLOCK);
    fcntl(pipeStdout[PIPE_READ], F_SETFL, O_NONBLOCK);
    fcntl(pipeStderr[PIPE_READ], F_SETFL, O_NONBLOCK);
}

/* build_args_string()
 * -------------------
 * Builds a single string containing all command arguments (excluding command
 * itself) separated by comma(s). Caller is responsible for freeing string
 *
 * argv: array of argument strings (argv[0] is command)
 * argc: number of command line arguments
 *
 * Returns: malloc'd string of joined arguments
 */
static char* build_args_string(char** argv, int argc)
{
    if (argc > 1) {
        int len = 1;
        for (int i = 1; i < argc; i++) {
            len += strlen(argv[i]) + COMMA_SPACE_LENGTH;
        }

        char* argsStr = malloc(len);
        argsStr[0] = '\0';

        for (int i = 1; i < argc; i++) {
            strcat(argsStr, argv[i]);
            if (i < argc - 1) {
                strcat(argsStr, ", ");
            }
        }

        return argsStr;
    }

    return strdup("");
}

/* redirect_process_pipes()
 * ------------------------
 * Redirects current process' stdin, stdout, stderr to specific pipes. Closes
 * unused pipe ends and duplicated correct ends onto stantard file descriptors
 *
 * pipeStdin: array containing file descriptors for stdin pipe
 * pipeStdout: array containing file descriptors for stdout pipe
 * pipeStderr: array containing file descriptors for stderr pipe
 */
static void redirect_process_pipes(int pipeStdin[PIPE_ENDS],
        int pipeStdout[PIPE_ENDS], int pipeStderr[PIPE_ENDS])
{
    close(pipeStdin[PIPE_WRITE]);
    dup2(pipeStdin[PIPE_READ], STDIN_FILENO);
    close(pipeStdin[PIPE_READ]);

    close(pipeStdout[PIPE_READ]);
    dup2(pipeStdout[PIPE_WRITE], STDOUT_FILENO);
    close(pipeStdout[PIPE_WRITE]);

    close(pipeStderr[PIPE_READ]);
    dup2(pipeStderr[PIPE_WRITE], STDERR_FILENO);
    close(pipeStderr[PIPE_WRITE]);
}

/* redirect_files()
 * ----------------
 * Redirects processs' stdin and/or stdout to specific files. If inputFile is
 * non-NULL, stdin is redirected from it. If outputFile is non-NULL, stdout is
 * redirected to it
 *
 * inputFile: path to input file to read from
 * outputFile: path to output file to write to
 */
static void redirect_files(const char* inputFile, const char* outputFile)
{
    // obtained from redir2.c (wk7)
    if (inputFile != NULL) {
        int inputFd = open(inputFile, O_RDONLY);
        if (inputFd < 0) {
            fprintf(stderr, "Error opening file \"%s\" for redirection\n",
                    inputFile);
        }
        dup2(inputFd, STDIN_FILENO);
        close(inputFd);
    }

    if (outputFile != NULL) {
        int outputFd = open(outputFile, O_WRONLY | O_CREAT | O_TRUNC, S_IRWXU);
        if (outputFd < 0) {
            fprintf(stderr, "Error opening file \"%s\" for redirection\n",
                    outputFile);
            exit(EXIT_STATUS_FILE_FAIL);
        } else {
            dup2(outputFd, STDOUT_FILENO);
            close(outputFd);
        }
    }
}

/* store_run_process_info()
 * ------------------------
 * Stores information about child process created by run_command() in processes
 * struct.
 *
 * processes: array of ChildProcess structs to store info
 * numProcesses: pointer to current number of stored processes
 * pid: process ID of created child
 * pipeStdin: file descriptors for stdin pipe
 * pipeStdout: file descriptors for stdout pipe
 * pipeStderr: file descriptors for stderr pipe
 * argv: array of command line argument strings
 * argc: number of command line arguments
 */
static void store_run_process_info(ChildProcess* processes, int* numProcesses,
        pid_t pid, const int pipeStdin[PIPE_ENDS],
        const int pipeStdout[PIPE_ENDS], const int pipeStderr[PIPE_ENDS],
        char** argv, int argc)
{

    processes[*numProcesses].pid = pid;
    processes[*numProcesses].fileDescStdin = pipeStdin[PIPE_WRITE];
    processes[*numProcesses].fileDescStdout = pipeStdout[PIPE_READ];
    processes[*numProcesses].fileDescStderr = pipeStderr[PIPE_READ];
    processes[*numProcesses].command = strdup(argv[0]);
    processes[*numProcesses].args = build_args_string(argv, argc);
    (*numProcesses)++;
}

/* handle_run_parent()
 * -------------------
 * Handles parent-side setup after run_command() creates child process.
 * Configures parent ends of pipes, prints process launch info, stores child
 * process details, checks for any finished children processes
 *
 * process: array of ChildProcess structs to store process info
 * numProcesses: pointer to current number of stored processes
 * pid: process ID of created child
 * pipeStdin: file descriptors for stdin pipe
 * pipeStdout: file descriptors for stdout pipe
 * pipeStderr: file descriptors for stderr pipe
 * argv: array of command line argument strings
 * argc: number of command line arguments
 * numRedirections: pointer to number of file redirections applied for this
 * process
 */
static void handle_run_parent(ChildProcess* processes, int* numProcesses,
        pid_t pid, int pipeStdin[PIPE_ENDS], int pipeStdout[PIPE_ENDS],
        int pipeStderr[PIPE_ENDS], char** argv, int argc, int numRedirections)
{
    setup_run_parent_pipes(pipeStdin, pipeStdout, pipeStderr);

    printf("Launched process \"%s\" with PID %d\n", argv[0], pid);
    if (numRedirections > 0) {
        printf("%d file redirection(s) applied\n", numRedirections);
    }

    store_run_process_info(processes, numProcesses, pid, pipeStdin, pipeStdout,
            pipeStderr, argv, argc);
    check_children(processes, numProcesses);
}

/* handle_run_child()
 * ------------------
 * Handles child-side setup after run_command() created child process. Sets new
 * process group, redirects pipes and files, executes given command
 *
 * execArgs: array of argument strings for execvp (execArgs[0] is the command)
 * inputFile: file to redirect stdin from
 * outputFile: file to redirect stdout to
 * pipeStdin: file descriptors for stdin pipe
 * pipeStdout: file descriptors for stdout pipe
 * pipeStderr: file descriptors for stderr pipe
 * commandName: name of command
 */
static void handle_run_child(char** execArgs, const char* inputFile,
        const char* outputFile, int pipeStdin[PIPE_ENDS],
        int pipeStdout[PIPE_ENDS], int pipeStderr[PIPE_ENDS],
        const char* commandName)
{
    setpgid(0, 0);
    redirect_process_pipes(pipeStdin, pipeStdout, pipeStderr);
    redirect_files(inputFile, outputFile);

    execvp(execArgs[0], execArgs);

    // if exec fails
    fprintf(stderr, "Failed to execute program \"%s\"\n", commandName);
    fflush(stderr);
    exit(EXIT_STATUS_EXEC_FAIL);
}

/* run_command()
 * -------------
 * Executes entire run command process. Parses arguments and file directions,
 * sets up pipes for stdin, stdout, stderr, forks child process, handles parent
 * and child side setups, tracks child in processes, and prints process launch
 * info
 *
 * processes: array of ChildProcess structs to store information about running
 * children
 * numProcesses: pointer to current number of stored processes
 * argv: array of command line argument strings (argv[0] is the command)
 * argc: number of command line arguments
 */
void run_command(
        ChildProcess* processes, int* numProcesses, char** argv, int argc)
{
    if (argc == 0 || argv == NULL || argv[0] == NULL) {
        fprintf(stderr, "Usage: run <program> [args and redirections]\n");
        return;
    }

    const char* inputFile = NULL;
    const char* outputFile = NULL;
    int numRedirections = 0;

    if (!parse_redirections(
                argv, argc, &inputFile, &outputFile, &numRedirections)) {
        return;
    }

    char* execArgs[argc + 1];
    build_exec_args(argv, argc, execArgs);

    int pipeStdin[PIPE_ENDS];
    int pipeStdout[PIPE_ENDS];
    int pipeStderr[PIPE_ENDS];

    if (!create_process_pipes(pipeStdin, pipeStdout, pipeStderr)) {
        return;
    }

    pid_t pid = fork();
    if (pid == -1) {
        perror("fork");
        return;
    }

    // parent
    if (pid > 0) {
        handle_run_parent(processes, numProcesses, pid, pipeStdin, pipeStdout,
                pipeStderr, argv, argc, numRedirections);
        // child
    } else {
        handle_run_child(execArgs, inputFile, outputFile, pipeStdin, pipeStdout,
                pipeStderr, argv[0]);
    }
}

/* list_command()
 * --------------
 * Prints list of all currently running child processes stored in processes
 * array.
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: pointer to current number of stored processes
 */
void list_command(ChildProcess* processes, int numProcesses)
{
    if (numProcesses == 0) {
        fprintf(stderr, "There are no active processes\n");
        return;
    }

    printf("Running processes (name, PID, arguments):\n");

    for (int i = 0; i < numProcesses; i++) {
        printf("%s, %d, \"%s\"\n", processes[i].command, processes[i].pid,
                processes[i].args);
    }
}

/* setup_signals()
 * ---------------
 * Configures signal handling for shell:
 * - SIGINT: handled by handle_sigint()
 * - SIGCHLD: blocked temporarily to safely reap child processes
 * - SIGPIPE: ignored to prevent termination when writing to closed pipes
 */
void setup_signals()
{
    // sigint - obtained from sig.c (wk6)
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigint;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, 0);

    // sigchld - obtained from sigchldtimedwait.c (wk6)
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, NULL);

    // sigpipe
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, 0);
}

/* get_child_process()
 * -------------------
 * Searches the processes array for a child process with the specified PID.
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: pointer to current number of stored processes
 * pid: process ID to search for
 *
 * ReturnsL pointer to ChildProcess with matching PID, otherwise NULL
 */
ChildProcess* get_child_process(
        ChildProcess* processes, int numProcesses, int pid)
{
    for (int i = 0; i < numProcesses; i++) {
        if (processes[i].pid == pid) {
            return &processes[i];
        }
    }
    return NULL;
}

/* read_command()
 * --------------
 * Reads and prints stdout and stderr output of child process specified by PID
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: number of processes currently stored in array
 * pidStr: string containing PID of child process to read from
 */
void read_command(ChildProcess* processes, int numProcesses, const char* pidStr)
{
    if (pidStr == NULL) {
        fprintf(stderr, "Usage: read <PID>\n");
        return;
    }

    int pid = atoi(pidStr);
    if (pid <= 0) {
        fprintf(stderr, "Invalid PID: %s\n", pidStr);
        return;
    }

    ChildProcess* child = get_child_process(processes, numProcesses, pid);

    if (child == NULL) {
        fprintf(stderr, "No process found with PID %d\n", pid);
        return;
    }

    printf("Output from PID %d:\n", pid);

    if (child->fileDescStdout != -1) {
        print_pipe_output(child->fileDescStdout, "stdout");
    }

    if (child->fileDescStderr != -1) {
        print_pipe_output(child->fileDescStderr, "stderr");
    }
}

/* build_message()
 * ---------------
 * Combine tokens from specific start indx into single message string for
 * send_command(), separated by spaces / appends a new line. Ensures message
 * does not exceed buffer size
 *
 * buffer: array of characters to store resulting message
 * bufferSize: size of buffer
 * tokens: array of strings to combine
 * numTokens: number of tokens in array
 */
void build_message(char* buffer, int bufferSize, char** tokens, int numTokens)
{
    buffer[0] = '\0';
    for (int i = SEND_MESSAGE_START_INDEX; i < numTokens; i++) {
        strncat(buffer, tokens[i], bufferSize - strlen(buffer) - 1);

        // add space between words
        if (i < numTokens - 1) {
            strncat(buffer, " ", bufferSize - strlen(buffer) - 1);
        }
    }
    strncat(buffer, "\n", bufferSize - strlen(buffer) - 1);
}

/* send_command()
 * --------------
 * Sends message to stdin of child process specified by PID. Validates PID and
 * ensures child process can receive input, then builds message from tokens and
 * writes it to child's stdin
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: number of processes currently stored in the array
 * tokens: array of strings containing command, PID, and message tokens
 * numTokens: number of tokens in array
 */
void send_command(
        ChildProcess* processes, int numProcesses, char** tokens, int numTokens)
{
    if (numTokens < MIN_TOKENS_SEND) {
        fprintf(stderr, "Usage: send <PID> <message>\n");
        return;
    }

    const char* pidStr = tokens[1];
    int pid = atoi(pidStr);
    if (pid <= 0) {
        fprintf(stderr, "Invalid PID: %s\n", pidStr);
        return;
    }

    ChildProcess* child = get_child_process(processes, numProcesses, pid);

    if (child == NULL) {
        fprintf(stderr, "No process found with PID %d\n", pid);
        return;
    }

    if (child->fileDescStdin == -1) {
        fprintf(stderr, "Unable to send messages to PID %d\n", pid);
        return;
    }

    // building message
    char message[MESSAGE_SIZE];
    build_message(message, sizeof(message), tokens, numTokens);

    // writing message
    ssize_t writtenBytes
            = write(child->fileDescStdin, message, strlen(message));
    if (writtenBytes == -1) {
        fprintf(stderr, "Could not write to PID %d\n", child->pid);
    } else {
        printf("Successfully sent message to PID %d\n", child->pid);
    }
}

/* wait_children_timeout()
 * ------------------------
 * Waits up to 1 second for child processses to change state, calling
 * check_children() on SIGCHLD signals to update processes array
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: pointer to the current number of stored processes; will be
 * updated
 */
static void wait_children_timeout(ChildProcess* processes, int* numProcesses)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);

    struct timespec timeout = {WAIT_CHILD_TIMEOUT_SEC, 0};

    while (*numProcesses > 0) {
        int sig = sigtimedwait(&mask, NULL, &timeout);

        // did not receive signal, stop waiting
        if (sig == -1) {
            if (errno == EAGAIN) {
                break; // quiet period elapsed
            }
        }

        else if (sig == SIGCHLD) {
            check_children(processes, numProcesses);
            // restart timers
            timeout.tv_sec = 1;
            timeout.tv_nsec = 0;
        }
    }
}

/* reset_command()
 * ---------------
 * Terminates all running child processes, cleans up resources, resets the
 * process count, and optionally prints completion message
 *
 * processes: array of ChildProcess structs representing running processes
 * numProcesses: pointer to current number of stored processes
 * printResetMessage: prints a message after resetting processes if true
 */
void reset_command(
        ChildProcess* processes, int* numProcesses, bool printResetMessage)
{
    // sigterm all alive child processes
    for (int i = 0; i < *numProcesses; i++) {

        // valid child process
        if (processes[i].pid > 0) {
            kill(processes[i].pid, SIGTERM);
        }
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    // block SIGCHLD so child termination signals don't interfere with cleanup
    sigprocmask(SIG_BLOCK, &mask, NULL);

    // 1sec timeout period
    wait_children_timeout(processes, numProcesses);

    // sigkill any child processes after 1sec
    for (int i = 0; i < *numProcesses; i++) {
        if (processes[i].pid > 0) {
            kill(processes[i].pid, SIGKILL);
        }
    }

    int status;
    while (waitpid(-1, &status, 0) > 0) {
        check_children(processes, numProcesses);
    }

    check_children(processes, numProcesses);

    // cleanup remaining child processes (not yet exited)
    for (int i = 0; i < *numProcesses; i++) {
        cleanup_process(&processes[i]);
    }
    *numProcesses = 0;

    if (printResetMessage) {
        printf("Reset done: processes terminated and memory freed\n");
    }
}

/* close_pipe_array()
 * ------------------
 * Closes all read and write file descriptos in array of pipes
 *
 * pipes: 2D array of pipe file descriptors (numPipes x PIPE_ENDS)
 * numPipes: number of pipes in array
 */
static void close_pipe_array(int (*pipes)[PIPE_ENDS], int numPipes)
{
    for (int i = 0; i < numPipes; i++) {
        close(pipes[i][PIPE_READ]);
        close(pipes[i][PIPE_WRITE]);
    }
}

/* free_pipeline_resources()
 * -------------------------
 * Frees memory allocated for pipeline of commands, including command arrays,
 * argument counts, optionally pipes and stderr pipes
 *
 * numCommands: number of commands in pipeline
 * commands: array of command argument arrays
 * commandArgCounts: array of argument counts for each command
 * pipes: array of pipe file descriptors
 * stderrPipes: array of stderr pipe file descriptors
 * freePipes: frees pipes array if true
 * freeStderrPipes frees stderrPipes array if true
 */
static void free_pipeline_resources(int numCommands, char*** commands,
        int* commandArgCounts, int (*pipes)[PIPE_ENDS],
        int (*stderrPipes)[PIPE_ENDS], bool freePipes, bool freeStderrPipes)
{
    for (int i = 0; i < numCommands; i++) {
        free((void*)commands[i]);
    }
    free((void*)commands);
    free(commandArgCounts);

    if (freePipes && pipes) {
        free(pipes);
    }

    if (freeStderrPipes && stderrPipes) {
        free(stderrPipes);
    }
}

/* parse_pipeline_commands()
 * -------------------------
 * Parses each command in pipeline into its arguments
 *
 * commands: array to store parsed argument arrays for each command
 * commandArgCounts: array to store the number of arguments for each command
 * tokens: array of pipeline command strings
 * numCommands: number of commands in the pipeline
 *
 * Returns: true if all commands parsed successfully, otherwise false and free
 * allocated memory on failure
 */
static bool parse_pipeline_commands(
        char*** commands, int* commandArgCounts, char** tokens, int numCommands)
{
    for (int i = 0; i < numCommands; i++) {
        commands[i]
                = split_space_not_quote(tokens[i + 1], &commandArgCounts[i]);
        if (!commands[i] || commandArgCounts[i] == 0) {
            fprintf(stderr, "Pipeline command parsing failed\n");

            // cleanup
            free_pipeline_resources(numCommands, commands, commandArgCounts,
                    NULL, NULL, false, false);
            return false;
        }
    }
    return true;
}

/* create_pipeline_pipes()
 * -----------------------
 * Creates pipes for pipeline of commands. Allocated array of pipes connect each
 * command to next. Cleans up and returns NULL if any pipe creation fails
 *
 * numCommands: number of commands in pipeline
 * commands: array of parsed command argument arrays
 * commandArgCounts: array of argument counts for each command
 */
static int (*create_pipeline_pipes(
        int numCommands, char*** commands, int* commandArgCounts))[PIPE_ENDS]
{
    int(*pipes)[PIPE_ENDS] = malloc((numCommands - 1) * sizeof(int[PIPE_ENDS]));
    if (!pipes) {
        return NULL;
    }

    for (int i = 0; i < numCommands - 1; i++) {
        if (pipe(pipes[i]) == -1) {
            perror("pipe");

            close_pipe_array(pipes, i);

            free_pipeline_resources(numCommands, commands, commandArgCounts,
                    pipes, NULL, false, false);
            return NULL;
        }
    }

    return pipes;
}

/* create_stderr_pipes()
 * ---------------------
 * Creates stderr pipes for each command in pipeline. Allocates array of pipes
 * so parent can read each command's stderr. Cleans up and return NULL if any
 * pipe creation fails
 *
 * numCommands: number of commands in pipeline
 * commands: array of parsed command argument arrays
 * commandArgCounts: array of argument counts for each command
 * pipes: array of main pipeline pipes to close on failure
 *
 * Returns: pointer to array of stderr pipes, otherwise NULL if pipe creation
 * fails
 */
static int (*create_stderr_pipes(int numCommands, char*** commands,
        int* commandArgCounts, int (*pipes)[PIPE_ENDS]))[PIPE_ENDS]
{
    int(*stderrPipes)[PIPE_ENDS] = malloc(numCommands * sizeof(int[PIPE_ENDS]));
    if (!stderrPipes) {
        return NULL;
    }

    for (int i = 0; i < numCommands; i++) {
        if (pipe(stderrPipes[i]) == -1) {
            perror("stderr pipe");

            // close previously created pipes
            close_pipe_array(pipes, numCommands - 1);
            close_pipe_array(stderrPipes, i);

            // cleanup commands
            free_pipeline_resources(numCommands, commands, commandArgCounts,
                    pipes, NULL, true, false);
            free(stderrPipes); // free malloced array; first i pipes created
            return NULL;
        }
    }

    return stderrPipes;
}

/* create_parent_pipes()
 * ---------------------
 * Creates stdin and stdout pipes for parent process in pipeline. Cleans up
 * previously created pipeline pipes and resources if creation fails
 *
 * numCommands: number of commands in pipeline
 * pipes: array of pipeline pipes to close on failure
 * commands: array of parsed command argument arrays
 * commandArgCounts: array of argument counts for each command
 * pipeStdin: array to store stdin pipe file descriptors
 * pipeStdout: array to store stdout pipe file descriptors
 */
static bool create_parent_pipes(int numCommands, int (*pipes)[PIPE_ENDS],
        char*** commands, int* commandArgCounts, int pipeStdin[PIPE_ENDS],
        int pipeStdout[PIPE_ENDS])
{
    if (pipe(pipeStdin) == -1 || pipe(pipeStdout) == -1) {
        perror("pipe");

        close_pipe_array(pipes, numCommands - 1);

        free_pipeline_resources(numCommands, commands, commandArgCounts, pipes,
                NULL, true, false);
        return false;
    }
    return true;
}

/* close_pipe_ends()
 * -----------------
 * Close both read and write ends of provided stdin and stdout pipes
 *
 * pipeStdin: array containint stdin pipe file descriptors
 * pipeStdout: array containing stdout pipe file descriptors
 */
static void close_pipe_ends(int pipeStdin[PIPE_ENDS], int pipeStdout[PIPE_ENDS])
{
    close(pipeStdin[PIPE_READ]);
    close(pipeStdin[PIPE_WRITE]);
    close(pipeStdout[PIPE_READ]);
    close(pipeStdout[PIPE_WRITE]);
}

/* cleanup_pipeline_resources()
 * ----------------------------
 * Closes all pipeline pipes, parent stdin/stdout pipes, frees allocated memory
 * for commands and argument counts
 *
 * numCommands: number of commands in pipeline
 * commands: array of parsed command argument arrays
 * commandArgCounts: array of argument counts for each command
 * pipes: array of pipeline pipes
 * pipeStdin: array containing stdin pipe file descriptors
 * pipeStdout: array containing stdout pipe file descriptors
 */
static void cleanup_pipeline_resources(int numCommands, char*** commands,
        int* commandArgCounts, int (*pipes)[PIPE_ENDS],
        int pipeStdin[PIPE_ENDS], int pipeStdout[PIPE_ENDS])
{
    close_pipe_array(pipes, numCommands - 1);

    close_pipe_ends(pipeStdin, pipeStdout);

    free_pipeline_resources(
            numCommands, commands, commandArgCounts, pipes, NULL, true, false);
}

/* store_pipeline_process_info()
 * -----------------------------
 * Stores child process' info in processes array, sets its stdin/stdout/stderr
 * for pipeline, prints launch info, closes its stderr write end
 *
 * processes: array of ChildProcess structs to store process info
 * numProcesses: pointer to the current number of stored processes
 * commandIndex: index of command in pipeline
 * pid: process ID of child
 * numCommands: number of commands in pipeline
 * commands: array of parsed command argument arrays
 * pipeStdin: parent stdin pipe file descriptors
 * pipeStdout: parent stdout pipe file descriptors
 * stderrPipes: array of stderr pipes for each command
 */
static void store_pipeline_process_info(ChildProcess* processes,
        int* numProcesses, int commandIndex, pid_t pid, int numCommands,
        char*** commands, const int pipeStdin[PIPE_ENDS],
        const int pipeStdout[PIPE_ENDS], int (*stderrPipes)[PIPE_ENDS])
{
    processes[*numProcesses].pid = pid;
    if (commandIndex == 0) {
        // only first process gets parent input
        processes[*numProcesses].fileDescStdin = pipeStdin[1];
    } else {
        processes[*numProcesses].fileDescStdin = -1;
    }

    if (commandIndex == numCommands - 1) {
        // only last process outputs to parent
        processes[*numProcesses].fileDescStdout = pipeStdout[PIPE_READ];
    } else {
        processes[*numProcesses].fileDescStdout = -1;
    }

    processes[*numProcesses].fileDescStderr
            = stderrPipes[commandIndex][PIPE_READ];
    processes[*numProcesses].command = strdup(commands[commandIndex][0]);
    processes[*numProcesses].args = strdup("");

    printf("Launched process \"%s\" with PID %d\n", commands[commandIndex][0],
            pid);
    (*numProcesses)++;

    // close (only need to read from it)
    close(stderrPipes[commandIndex][PIPE_WRITE]);
}

/* setup_child_pipeline_fds()
 * --------------------------
 * Configures file descriptors for child process in pipeline
 * Sets stdin, stdout, stderr depending on command's position, closes all unused
 * pipe ends in child
 *
 * commandIndex: index of command in pipeline
 * numCommands: number of commands in pipeline
 * pipes: array of pipes connecting commands
 * pipeStdin: pipe for parent to write input to the pipeline
 * pipeStdout: pipe for child to write output back to parent
 * stderrPipes: array of stderr pipes for each command
 */
static void setup_child_pipeline_fds(int commandIndex, int numCommands,
        int (*pipes)[PIPE_ENDS], int pipeStdin[PIPE_ENDS],
        int pipeStdout[PIPE_ENDS], int (*stderrPipes)[PIPE_ENDS])
{
    // close all stderr pipe read ends in child
    for (int j = 0; j < numCommands; j++) {
        close(stderrPipes[j][PIPE_READ]);
    }

    // stdin setup
    if (commandIndex == 0) {
        dup2(pipeStdin[PIPE_READ], STDIN_FILENO); // first process
    } else {
        dup2(pipes[commandIndex - 1][PIPE_READ],
                STDIN_FILENO); // middle / last process
    }

    // stdout setup
    if (commandIndex == numCommands - 1) {
        dup2(pipeStdout[PIPE_WRITE], STDOUT_FILENO); // last process
    } else {
        dup2(pipes[commandIndex][PIPE_WRITE],
                STDOUT_FILENO); // first / middle process
    }

    // stderr setup
    dup2(stderrPipes[commandIndex][PIPE_WRITE], STDERR_FILENO);

    close_pipe_array(pipes, numCommands - 1);

    for (int k = 0; k < numCommands; k++) {
        close(stderrPipes[k][PIPE_WRITE]);
    }

    close_pipe_ends(pipeStdin, pipeStdout);
}

/* setup_pipeline_pipes()
 * ----------------------
 * Creates and sets up all pipes needed for pipeline of commands:
 * - pipes connecting commands (stdin/stdout)
 * - stderr pipes for each command
 * - parent pipes for writing to first command and reading from last
 *
 * numCommands: number of commands in the pipeline
 * commands: array of parsed command argument arrays
 * commandArgCounts: array of argument counts for each command
 * pipes: pointer to store array of pipeline pipes
 * stderrPipes: pointer to store the array of stderr pipes
 * pipeStdin: pipe for parent input to first command
 * pipeStdout: pipe for output from last command to parent
 *
 * Returns: true if all pipes successsfully created, otherwise false
 */
static bool setup_pipeline_pipes(int numCommands, char*** commands,
        int* commandArgCounts, int (**pipes)[PIPE_ENDS],
        int (**stderrPipes)[PIPE_ENDS], int pipeStdin[PIPE_ENDS],
        int pipeStdout[PIPE_ENDS])
{
    // create pipes for command chaining (stdin/stdout between processes)
    *pipes = create_pipeline_pipes(numCommands, commands, commandArgCounts);
    if (!*pipes) {
        return false;
    }

    // create stderr pipes
    *stderrPipes = create_stderr_pipes(
            numCommands, commands, commandArgCounts, *pipes);
    if (!*stderrPipes) {
        return false;
    }

    // creating pipeline pipes [parent <-> first/last stage]
    if (!create_parent_pipes(numCommands, *pipes, commands, commandArgCounts,
                pipeStdin, pipeStdout)) {
        return false;
    }

    return true;
}

/* check_pipeline_tokens()
 * -----------------------
 * Checks pipeline command has at least minimum required number of tokens
 * (commands). Prints error message if not
 *
 * numTokens: number of tokens in pipeline command
 *
 * Returns: true if valid, otherwise false
 */
static bool check_pipeline_tokens(int numTokens)
{
    if (numTokens < MIN_TOKENS_PIPELINE) {
        fprintf(stderr,
                "Pipeline needs at least 2 commands\nUsage: pipeline "
                "\"<program> [args]\" \"<program> [args]\" ...\n");
        return false;
    }
    return true;
}

/* pipeline_command()
 * ------------------
 * Executes pipeline of commands. Sets up pipes, fork children, redirects file
 * descriptors, execute commands, stores child process information
 *
 * processes: array of ChildProess structs to store info about spawned children
 * numProcesses: pointer to number of stored processes
 * tokens: array of command line tokens
 * numTokens: number of tokens in array
 */
void pipeline_command(ChildProcess* processes, int* numProcesses, char** tokens,
        int numTokens)
{
    (void)tokens;
    if (!check_pipeline_tokens(numTokens)) {
        return;
    }
    int numCommands = numTokens - 1; // tokens[0] == 'pipeline'
    char*** commands = (char***)malloc(numCommands * sizeof(char**));
    int* commandArgCounts = malloc(numCommands * sizeof(int));
    if (!parse_pipeline_commands(
                commands, commandArgCounts, tokens, numCommands)) {
        return;
    }
    int(*pipes)[PIPE_ENDS] = NULL;
    int(*stderrPipes)[PIPE_ENDS] = NULL;
    int pipeStdin[PIPE_ENDS];
    int pipeStdout[PIPE_ENDS];
    if (!setup_pipeline_pipes(numCommands, commands, commandArgCounts, &pipes,
                &stderrPipes, pipeStdin, pipeStdout)) {
        return;
    }
    pid_t pid;
    for (int i = 0; i < numCommands; i++) {
        pid = fork();
        if (pid == -1) {
            perror("fork");
            cleanup_pipeline_resources(numCommands, commands, commandArgCounts,
                    pipes, pipeStdin, pipeStdout);
            return;
        }
        if (pid > 0) { // parent
            store_pipeline_process_info(processes, numProcesses, i, pid,
                    numCommands, commands, pipeStdin, pipeStdout, stderrPipes);
        } else { // child
            setup_child_pipeline_fds(
                    i, numCommands, pipes, pipeStdin, pipeStdout, stderrPipes);
            execvp(commands[i][PIPE_READ], commands[i]);
            perror("execvp");
            exit(EXIT_STATUS_GENERAL_FAIL);
        }
    }
    // close unused ends in parent
    close_pipe_array(pipes, numCommands - 1);
    close(pipeStdin[PIPE_READ]); // parent writes to this pipe
    close(pipeStdout[PIPE_WRITE]); // parent reads from this pipe
    // cleanup
    free_pipeline_resources(
            numCommands, commands, commandArgCounts, pipes, NULL, true, false);
    free(stderrPipes); // separate since pipes still need to be closed first
}

void job_command(ChildProcess* processes, int* numProcesses, char** tokens,
        int numTokens); // forward declaration

/* handle_shell_command()
 * ----------------------
 * Executes single shell command, handling interna shell commands (help, exit,
 * run list, read, send, reset, job, pipeline), updates child process states,
 * prints errors for unknown commands
 *
 * processes: array of ChildProcess structs to track spawned processes
 * numProcesses: pointer to current number of stored processes
 * tokens: array of command line tokens
 * numTokens: number of tokens in array
 * jobMode: true if shell is in job control mode
 * exitFlag: pointer to flag indicating if shell should exit
 */
void handle_shell_command(ChildProcess* processes, int* numProcesses,
        char** tokens, int numTokens, bool jobMode, bool* exitFlag)
{
    if (numTokens == 0 || tokens == NULL) {
        return;
    }

    if (strcmp(tokens[0], "help") == 0) {
        print_help_summary();
    } else if (strcmp(tokens[0], "exit") == 0 && !jobMode) {
        reset_command(processes, numProcesses, false);
        *exitFlag = true;
    } else if (strcmp(tokens[0], "run") == 0) {
        if (numTokens == 1) {
            run_command(processes, numProcesses, NULL, 0);
        } else {
            run_command(processes, numProcesses, tokens + 1, numTokens - 1);
        }
    } else if (strcmp(tokens[0], "list") == 0) {
        list_command(processes, *numProcesses);
    } else if (strcmp(tokens[0], "read") == 0) {
        if (numTokens == 1) {
            fprintf(stderr, "Usage: read <PID>\n");
        } else {
            read_command(processes, *numProcesses, tokens[1]);
        }
    } else if (strcmp(tokens[0], "send") == 0) {
        send_command(processes, *numProcesses, tokens, numTokens);
    } else if (strcmp(tokens[0], "reset") == 0) {
        reset_command(processes, numProcesses, true);
    } else if (strcmp(tokens[0], "job") == 0 && !jobMode) {
        job_command(processes, numProcesses, tokens, numTokens);
    } else if (strcmp(tokens[0], "pipeline") == 0) {
        pipeline_command(processes, numProcesses, tokens, numTokens);
    } else {
        fprintf(stderr, "Unknown command: \"%s\"\n", tokens[0]);
        fprintf(stderr, "For available commands, type \"help\"\n");
    }

    check_children(processes, numProcesses);
}

/* job_command()
 * -------------
 * Runs commands form job file line by line, skipping empty lines and comments,
 * executes each through handle_shell_command() in job mode
 *
 * processes: array of ChildProcess structs to track spawned processes
 * numProcesses: pointer to current number of stored processes;
 * tokens: array of command line tokens
 * numTokens: number of tokens in array
 */
void job_command(ChildProcess* processes, int* numProcesses, char** tokens,
        int numTokens)
{
    if (numTokens < MIN_TOKENS_JOB) {
        fprintf(stderr, "Usage: job <filename> \n");
        return;
    }

    const char* fileName = tokens[1];
    FILE* file = fopen(fileName, "r");
    char* line = NULL;
    size_t len = 0;
    ssize_t lineRead;
    int jobIndex = 1;
    bool exitFlag = false;

    if (file == NULL) {
        fprintf(stderr, "Error opening the job file \"%s\"\n", fileName);
        return;
    }

    printf("Running job file \"%s\"\n", fileName);

    while ((lineRead = getline(&line, &len, file)) != -1) {
        // trim newline char at end
        if (lineRead > 0 && line[lineRead - 1] == '\n') {
            line[lineRead - 1] = '\0';
        }

        // ignore empty lines / lines starting with #
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }

        printf("Job [%d]: \"%s\"\n", jobIndex++, line);

        // tokenize and execute
        int numFileLineTokens = 0;
        char** fileLineTokens = split_space_not_quote(line, &numFileLineTokens);

        if (fileLineTokens && numFileLineTokens > 0) {
            handle_shell_command(processes, numProcesses, fileLineTokens,
                    numFileLineTokens, true, &exitFlag);
        }
        free((void*)fileLineTokens);
    }
    free(line);
    fclose(file);
    printf("Job file execution completed\n");
}

/* process_sigint()
 * ----------------
 * Sends SIGINT to the last child process in array and prints status. Resets
 * sigIntFlag to false
 *
 * processes: array of ChildProcess structs
 * numProcesses: pointer to current number of stored processes;
 */
void process_sigint(ChildProcess* processes, int numProcesses)
{
    sigIntFlag = false;
    if (numProcesses > 0) {
        pid_t lastPid = processes[numProcesses - 1].pid;

        // send sigint to child process
        if (kill(lastPid, SIGINT) == 0) {
            printf("Sent signal %d to PID %d\n", SIGINT, lastPid);
        } else {
            fprintf(stderr, "Could not deliver signal %d to PID %d\n", SIGINT,
                    lastPid);
        }
    } else {
        fprintf(stderr, "There are no active processes\n");
    }
    fflush(stdout);
}

/* print_prompt_message()
 * ----------------------
 * Prints shell prompt "uqcshell> ", flushes tdout to ensure it appears
 * immediately
 */
static void print_prompt_message()
{
    printf("uqcshell> ");
    fflush(stdout);
}

/* handle_empty_line()
 * -------------------
 * Handles empty input line by freeing memory, checking for terminated child
 * processes, and printing shell prompt
 *
 * line: pointer to input line to be freed
 * processes: array of ChildProcess structs tracking active processes
 * numProcesses: pointer to the number of active processes
 */
static void handle_empty_line(
        char* line, ChildProcess* processes, int* numProcesses)
{
    free(line);
    check_children(processes, numProcesses);
    print_prompt_message();
}

/* free_line_tokens()
 * ------------------
 * Frees memory allocated for array of command tokens and input line
 *
 * tokens: array of command line tokens to free
 * line: pointer to the input line to free
 */
static void free_line_tokens(char** tokens, char* line)
{
    free((void*)tokens);
    free(line);
}

/* main()
 * ------
 * Startup and primary loop for uqcshell. Initialises shell state, sets up
 * signal handlers, and repeatedly reads and processes user commands. Handles
 * empty lines, signals, and commands execution, and cleans up resources before
 * exiting
 */
int main()
{
    char* line = NULL;
    ChildProcess processes[MAX_PROCESSES];
    int numProcesses = 0;
    bool exitFlag = false;

    setup_signals();
    printf("Hello! You're now in uqcshell, written by s4882197\n");
    printf("For available commands, type \"help\"\n");
    printf("uqcshell> ");
    fflush(stdout);

    while ((line = read_line(stdin)) != NULL) {
        if (sigIntFlag) {
            process_sigint(processes, numProcesses);
        }

        if (line[0] == '\0') {
            handle_empty_line(line, processes, &numProcesses);
            continue;
        }

        check_children(processes, &numProcesses);
        int numTokens = 0;
        char** tokens = split_space_not_quote(line, &numTokens);

        if (tokens == NULL || numTokens == 0) {
            handle_empty_line(line, processes, &numProcesses);
            continue;
        }

        handle_shell_command(
                processes, &numProcesses, tokens, numTokens, false, &exitFlag);

        if (exitFlag) {
            free_line_tokens(tokens, line);
            break;
        }
        free_line_tokens(tokens, line);
        print_prompt_message();
    }
    if (feof(stdin)) {
        printf("\n");
    }
    reset_command(processes, &numProcesses, false);
    printf("Thanks for using uqcshell\n");
    return 0;
}
