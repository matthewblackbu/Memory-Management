#include <iostream>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/errno.h>
#include <linux/ptrace.h>
#include <sys/user.h>
#include <signal.h>
#include <cstring>
#include <vector>
#include <algorithm>

bool lfuPageFault(std::vector<unsigned long long>& pages,
                  std::vector<int>& frequencies,
                  unsigned long long page_num,
                  int page_allocation) {

    // Check whether the page is already in memory
    auto it = std::find(pages.begin(), pages.end(), page_num);

    if (it != pages.end()) {
        // Page hit: increase its access frequency
        int index = it - pages.begin();
        frequencies[index]++;
        return false;
    }

    // If there is still an empty frame, add the page
    if (pages.size() < page_allocation) {
        pages.push_back(page_num);
        frequencies.push_back(1);
        return true;
    }

    // Find the page with the lowest frequency
    auto least_used = std::min_element(
        frequencies.begin(), frequencies.end());

    int index = least_used - frequencies.begin();

    // Remove the least frequently used page
    pages.erase(pages.begin() + index);
    frequencies.erase(frequencies.begin() + index);

    // Add the new page
    pages.push_back(page_num);
    frequencies.push_back(1);

    return true;
}

bool clockPageFault(std::vector<unsigned long long>& pages,
                    std::vector<int>& reference_bits,
                    unsigned long long page_num,
                    int page_allocation,
                    int& clock_hand) {

    // Check whether the page is already in memory
    auto it = std::find(pages.begin(), pages.end(), page_num);

    if (it != pages.end()) {
        // Page hit: set its reference bit
        int index = it - pages.begin();
        reference_bits[index] = 1;
        return false;
    }

    // If there is still an empty frame, add the page
    if (pages.size() < page_allocation) {
        pages.push_back(page_num);
        reference_bits.push_back(1);
        return true;
    }

    // Find a page whose reference bit is 0
    while (reference_bits[clock_hand] == 1) {
        reference_bits[clock_hand] = 0;
        clock_hand = (clock_hand + 1) % page_allocation;
    }

    // Replace that page
    pages[clock_hand] = page_num;
    reference_bits[clock_hand] = 1;

    // Move the clock hand forward
    clock_hand = (clock_hand + 1) % page_allocation;

    return true;
}

bool lruPageFault(std::vector<unsigned long long>& pages,
                  unsigned long long page_num,
                  int page_allocation) {

    // Check whether the page is already in memory
    auto it = std::find(pages.begin(), pages.end(), page_num);

    if (it != pages.end()) {
        // Page hit: move it to the most recently used position
        pages.erase(it);
        pages.push_back(page_num);
        return false;
    }

    // Page fault: remove the least recently used page if memory is full
    if (pages.size() >= page_allocation) {
        pages.erase(pages.begin());
    }

    // Add the new page as the most recently used
    pages.push_back(page_num);

    return true;
}

bool fifoPageFault(std::vector<unsigned long long>& pages,
                   unsigned long long page_num,
                   int page_allocation) {

    // Check whether the page is already in memory
    if (std::find(pages.begin(), pages.end(), page_num) != pages.end()) {
        return false; // Page hit
    }

    // If memory is full, remove the oldest page
    if (pages.size() >= page_allocation) {
        pages.erase(pages.begin());
    }

    // Load the new page
    pages.push_back(page_num);

    return true; // Page fault
}

int main(int argc, char* argv[]) {
    const char* policy = "fifo";  // Default page replacement policy
    int page_allocation = 10;     // Default maximum number of pages
    bool verbose = false;         // Print every memory reference
    bool quiet = false;           // Only print summary information
    
    int opt;
    while ((opt = getopt(argc, argv, "+p:n:vq")) != -1) { // Parse command-line options
        switch (opt) {
            case 'p':
                policy = optarg;
                break;

            case 'n':
                page_allocation = atoi(optarg);
                break;

            case 'v':
                verbose = true;
                break;

            case 'q':
                quiet = true;
                break;

            default:
                std::cerr << "Usage: " << argv[0]
                        << " [-p fifo|lru|clock|lfu] [-n NNNN] [-v] [-q] program [args...]\n";
                return 1;
        }
    }
    pid_t ch_pid = fork();
    if (ch_pid == 0) {
        // Tell parent to trace this process
        ptrace(static_cast<__ptrace_request>(PTRACE_TRACEME), getpid(), nullptr, nullptr);
        raise(SIGSTOP); // stop myself so the parent can start tracing
        execvp(argv[optind], &argv[optind]);
        perror("execvp");
        _exit(127);
    } else {
        user_regs_struct regs;
        int status;
        long page_size = sysconf(_SC_PAGESIZE);
        std::vector<unsigned long long> pages;
        std::vector<int> reference_bits;
        int clock_hand = 0;
        std::vector<int> frequencies;
        unsigned long long ref_count = 0;
        unsigned long long page_fault_count = 0;
        unsigned long long previous_page = 0;
        bool first_reference = true;
        // Wait for the child to stop itself
        waitpid(ch_pid, &status, 0);

        // Let the child continue until execvp() successfully executes
        ptrace((__ptrace_request)PTRACE_CONT, ch_pid, nullptr, nullptr);
        waitpid(ch_pid, &status, 0);

        // Trace each instruction
        while (WIFSTOPPED(status)) {

            // Get the child's current registers
            if (ptrace((__ptrace_request)PTRACE_GETREGS,
                    ch_pid, nullptr, &regs) == -1) {
                perror("PTRACE_GETREGS");
                break;
            }

            // Get the instruction address
            unsigned long long mem_addr = regs.rip;

            // Calculate the virtual page number
            unsigned long long page_num = mem_addr / page_size;
            // Count this memory reference
            ref_count++;

            // Check for a page fault using FIFO
            bool page_fault;

            if (strcmp(policy, "lru") == 0) {
                page_fault = lruPageFault(pages, page_num, page_allocation);
            } else if (strcmp(policy, "clock") == 0) {
                page_fault = clockPageFault(
                    pages, reference_bits, page_num, page_allocation, clock_hand);
            } else if (strcmp(policy, "lfu") == 0) {
                page_fault = lfuPageFault(
                    pages, frequencies, page_num, page_allocation);
            } else {
                page_fault = fifoPageFault(pages, page_num, page_allocation);
            }

            if (page_fault) {
                page_fault_count++;
            }
            bool new_page = first_reference || page_num != previous_page;

            if (!quiet && (verbose || new_page)) {
                std::printf("[%llu/%llu] At: %llx",
                            ref_count, page_fault_count, mem_addr);

                if (new_page) {
                    std::printf(" Page: %llx", page_num);
                }

                std::printf("\n");
            }

            previous_page = page_num;
            first_reference = false;

            // Execute exactly one instruction
            if (ptrace((__ptrace_request)PTRACE_SINGLESTEP,
                    ch_pid, nullptr, nullptr) == -1) {
                perror("PTRACE_SINGLESTEP");
                break;
            }

            // Wait for the child to stop again
            if (waitpid(ch_pid, &status, 0) == -1) {
                perror("waitpid");
                break;
            }
        }
        double fault_rate = 0.0;

        if (ref_count > 0) {
            fault_rate = 100.0 * page_fault_count / ref_count;
        }

        std::printf("Page Allocation: %d, RefCount: %llu, Page Faults: %llu (%.4f%%)\n",
        page_allocation, ref_count, page_fault_count, fault_rate);
        std::cout << "From Parent" << std::endl;
    }
    return 0;
}
