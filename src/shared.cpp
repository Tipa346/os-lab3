#include "shared.h"

#include <cerrno>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <windows.h>
static HANDLE g_mutex = NULL;
static HANDLE g_map   = NULL;
#else
#include <fcntl.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
static sem_t *g_sem = SEM_FAILED;
static std::string g_shm_name;
#endif

static const uint32_t MAGIC = 0x4C414233;
static SharedData *g_data = nullptr;

SharedData *shared_data() { return g_data; }

void shared_lock() {
#ifdef _WIN32
    WaitForSingleObject(g_mutex, INFINITE);
#else
    while (sem_wait(g_sem) == -1 && errno == EINTR) {}
#endif
}

void shared_unlock() {
#ifdef _WIN32
    ReleaseMutex(g_mutex);
#else
    sem_post(g_sem);
#endif
}

bool shared_open(const char *name) {
    std::string base = name;
#ifdef _WIN32
    g_mutex = CreateMutexA(NULL, FALSE, (base + "_mutex").c_str());
    if (!g_mutex) return false;
    shared_lock();
    g_map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                               0, sizeof(SharedData), (base + "_shm").c_str());
    if (g_map)
        g_data = (SharedData *)MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS,
                                             0, 0, sizeof(SharedData));
    if (!g_data) {
        shared_unlock();
        if (g_map) CloseHandle(g_map);
        CloseHandle(g_mutex);
        g_map = g_mutex = NULL;
        return false;
    }
#else
    g_shm_name = base + "_shm";
    g_sem = sem_open((base + "_sem").c_str(), O_CREAT, 0600, 1);
    if (g_sem == SEM_FAILED) return false;
    shared_lock();
    int fd = shm_open(g_shm_name.c_str(), O_CREAT | O_RDWR, 0600);
    void *p = MAP_FAILED;
    if (fd >= 0) {
        if (ftruncate(fd, sizeof(SharedData)) == 0) 
            p = mmap(NULL, sizeof(SharedData), PROT_READ | PROT_WRITE,
                     MAP_SHARED, fd, 0);
        close(fd);                                    
    }
    if (p == MAP_FAILED) {
        shared_unlock();
        sem_close(g_sem);
        return false;
    }
    g_data = (SharedData *)p;
#endif
    if (g_data->magic != MAGIC) {                  
        memset(g_data, 0, sizeof *g_data);
        g_data->magic = MAGIC;
    }
    g_data->attached++;
    shared_unlock();
    return true;
}

void shared_close() {
    if (!g_data) return;
    shared_lock();
    g_data->attached--;
#ifndef _WIN32
    if (g_data->attached <= 0)
        shm_unlink(g_shm_name.c_str());
#endif
    shared_unlock();
#ifdef _WIN32
    UnmapViewOfFile(g_data);
    CloseHandle(g_map);
    CloseHandle(g_mutex);
#else
    munmap(g_data, sizeof(SharedData));
    sem_close(g_sem);
#endif
    g_data = nullptr;
}