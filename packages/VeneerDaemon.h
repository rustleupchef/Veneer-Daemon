#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <stdbool.h>
#include <semaphore.h>

#pragma pack(push, 1)
typedef struct {
    int64_t inputByteSize;
    int64_t outputByteSize;
    int64_t inputMatrixRows;
    int64_t inputMatrixCols;
    int64_t outputMatrixRows;
    int64_t outputMatrixCols;
} SchemaHeader;
#pragma pack(pop)

typedef struct {
    SchemaHeader* header;
    uint8_t* inputBytes;
    uint8_t* outputBytes;
    int64_t* inputMatrix;
    int64_t* outputMatrix;

} Schema;

typedef struct {
    size_t offset;
} StreamHeader;

typedef struct {
    uint8_t type;
    size_t size;
} DataHeader;

typedef struct {
    void* map;
    size_t size;
} MappedFile;

typedef struct {
    sem_t* sem;
    char filepath[256];
} Semaphore;

typedef struct {
    const char* channel;
    int8_t isClient;
    bool active;
    MappedFile flag;
    MappedFile schema;
    MappedFile input;
    MappedFile output;
    Semaphore client;
    Semaphore receiver;
} ConnectionContext;

#define EMPTY_MAPPED_FILE {.map = MAP_FAILED, .size = 0}
#define EMPTY_SEMAPHORE {.sem = SEM_FAILED, .filepath = ""}

static ConnectionContext connectionFiles = {
    .channel = "",
    .isClient = -1,
    .active = true,
    .flag = EMPTY_MAPPED_FILE,
    .schema = EMPTY_MAPPED_FILE,
    .input = EMPTY_MAPPED_FILE,
    .output = EMPTY_MAPPED_FILE,
    .client = EMPTY_SEMAPHORE,
    .receiver = EMPTY_SEMAPHORE
};

Schema getSchema () {
    Schema schema = {NULL, NULL, NULL, NULL, NULL};
    if (!connectionFiles.active) return schema;

    schema.header = (SchemaHeader *) connectionFiles.schema.map;
    
    uint8_t *current_ptr = (uint8_t *) connectionFiles.schema.map + sizeof(SchemaHeader);
    
    schema.inputBytes = current_ptr;
    current_ptr += schema.header->inputByteSize;
    
    schema.outputBytes = current_ptr;
    current_ptr += schema.header->outputByteSize;

    schema.inputMatrix = (int64_t *) current_ptr;
    size_t inputMatrixTotalElements = schema.header->inputMatrixCols * schema.header->inputMatrixRows;
    current_ptr += inputMatrixTotalElements * sizeof(int64_t);
    
    schema.outputMatrix = (int64_t *) current_ptr;

    return schema;
}

size_t getSizeofType(uint8_t type) {
    switch (type)
    {
        case 1:
            return sizeof(uint8_t);
        case 2:
            return sizeof(char);
        case 3:
            return sizeof(int);
        case 4:
            return sizeof(int64_t);
        case 5:
            return sizeof(float);
        case 6:
            return sizeof(double);
        default:
            return 0;
    }
}

size_t getInputSize(Schema schema) {
    size_t total = 0;
    for (int i = 0; i < schema.header->inputMatrixRows; i++) {
        size_t typeSize = getSizeofType(schema.inputBytes[i]);
        size_t typeCount = 1;
        for (int j = 0; j < schema.header->inputMatrixCols; j++) {
            typeCount *= schema.inputMatrix[schema.header->inputMatrixCols * i + j];
        }
        total += sizeof(DataHeader) + typeSize * typeCount;
    }
    return total;
}

size_t getOutputSize(Schema schema) {
    size_t total = 0;
    for (int i = 0; i < schema.header->outputMatrixRows; i++) {
        size_t typeSize = getSizeofType(schema.outputBytes[i]);
        size_t typeCount = 1;
        for (int j = 0; j < schema.header->outputMatrixCols; j++) {
            typeCount *= schema.outputMatrix[schema.header->outputMatrixCols * i + j];
        }
        total += sizeof(DataHeader) + typeSize * typeCount;
    }
    return total;
}

size_t getMappedFileSize(Schema schema, int isInput) {
    return (isInput ? getInputSize(schema) : getOutputSize(schema)) + sizeof(StreamHeader);
}

MappedFile mapFile(const char* channel, const char* file, int isIO, int isInput) {
    MappedFile mmf = EMPTY_MAPPED_FILE;

    char filepath[256];
    snprintf(filepath, sizeof(filepath), "/dev/shm/%s/%s", channel, file);

    int fd = open(filepath, O_RDWR);
    if (fd == -1) {
        perror("Failed to open the file");
        return mmf;
    }

    size_t size;
    if (isIO) {
        size = getMappedFileSize(getSchema(), isInput);
        if (ftruncate(fd, size) == -1) {
            perror("Failed to resize file");
            close(fd);
            return mmf;
        }
    } else {
        struct stat sb;
        if (fstat(fd, &sb) == -1) {
            perror("Failed to get file status");
            close(fd);
            return mmf;
        }
        size = sb.st_size;
    }

    void* map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, 0);
    if (map == MAP_FAILED) {
        perror("Failure to map file");
        close(fd);
        return mmf;
    }

    if (isIO) {
        StreamHeader* header = (StreamHeader*) map;
        header->offset = sizeof(header);
    }

    mmf.map = map;
    mmf.size = size;

    close(fd);

    return mmf;
}

void setFlagPointer() {
    if (connectionFiles.flag.map != MAP_FAILED) {
        return;
    }
    connectionFiles.flag = mapFile(connectionFiles.channel, "Flag", false, false);
}

void setSchemaPointer() {
    if (connectionFiles.schema.map != MAP_FAILED) {
        return;
    }
    connectionFiles.schema = mapFile(connectionFiles.channel, "Schema", false, false);
}

void setInputPointer() {
    if (connectionFiles.input.map != MAP_FAILED) {
        return;
    }
    connectionFiles.input = mapFile(connectionFiles.channel, "Input", true, true);
}

void setOutputPointer() {
    if (connectionFiles.output.map != MAP_FAILED) {
        return;
    }
    connectionFiles.output = mapFile(connectionFiles.channel, "Output", true, false);
}

void setPointers() {
    setFlagPointer();
    setSchemaPointer();
    setInputPointer();
    setOutputPointer();
}

int getFlag() {
    if (!connectionFiles.active) return -1;
    
    unsigned char *single_byte = (unsigned char *) connectionFiles.flag.map;
    uint8_t value = single_byte[0];
    
    return value;
}

int setFlag(uint8_t value) {
    if (!connectionFiles.active) return -1;
    
    uint8_t* single_byte = (uint8_t*) connectionFiles.flag.map;
    single_byte[0] = value;
    
    return 0;
}

Semaphore openSemaphore(const char* name) {
    Semaphore semaphore = EMPTY_SEMAPHORE;
    snprintf(semaphore.filepath, sizeof(semaphore.filepath), "/dev/shm/%s/%s_sem", connectionFiles.channel, name);

    bool isNew = (access(semaphore.filepath, F_OK) != 0);

    int fd = open(semaphore.filepath, O_CREAT | O_RDWR, 0666);
    if (fd == -1) {
        perror("Failed to open semaphore file");
        return semaphore;
    }

    if (ftruncate(fd, sizeof(sem_t)) == -1) {
        perror("Failed to resize semaphore file");
        close(fd);
        return semaphore;
    }

    void* map = mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);

    if (map == MAP_FAILED) {
        perror("Failed to map semaphore");
        return semaphore;
    }

    sem_t* sem = (sem_t*)map;

    if (isNew) {
        if (sem_init(sem, 1, 0) == -1) {
            perror("Failed to init semaphore");
            munmap(map, sizeof(sem_t));
            return semaphore;
        }
    }

    semaphore.sem = sem;
    return semaphore;
}

void setClientSemaphore() {
    if (connectionFiles.client.sem != SEM_FAILED) {
        return;
    }
    connectionFiles.client = openSemaphore("client");
}

void setReceiverSemaphore() {
    if (connectionFiles.receiver.sem != SEM_FAILED) {
        return;
    }
    connectionFiles.receiver = openSemaphore("receiver");
}

void setSemaphores() {
    setClientSemaphore();
    setReceiverSemaphore();
}

void unmapPointer(MappedFile mmf) {
    munmap(mmf.map, mmf.size);
}

void unmapPointers() {
    unmapPointer(connectionFiles.flag);
    unmapPointer(connectionFiles.schema);
    unmapPointer(connectionFiles.input);
    unmapPointer(connectionFiles.output);   
}

void closeSemaphore(Semaphore semaphore) {
    if (semaphore.sem == NULL) {
        return;
    }
    if (connectionFiles.isClient) {
        sem_destroy(semaphore.sem);
        unlink(semaphore.filepath);
    }
    munmap(semaphore.sem, sizeof(sem_t));
}

void closeSemaphores() {
    closeSemaphore(connectionFiles.client);
    closeSemaphore(connectionFiles.receiver);
}

void cleanup() {
    sem_t* postSem = connectionFiles.isClient ? connectionFiles.client.sem : connectionFiles.receiver.sem;
    sem_post(postSem);

    unmapPointers();
    closeSemaphores();
    connectionFiles.active = false;
}

void setup(const char* channel, bool isClient) {
    connectionFiles.channel = channel;
    connectionFiles.isClient = isClient;
    connectionFiles.active = true;
    setPointers();
    setSemaphores();
    if (!connectionFiles.isClient) {
        sem_wait(connectionFiles.client.sem);

        if (getFlag() == false) {
            cleanup();
            return;
        }
    }
    setFlag(1);
}

int terminate() {

    setFlag(0);
    if (connectionFiles.isClient) {
        sem_post(connectionFiles.client.sem);
        sem_wait(connectionFiles.receiver.sem);
    }
    cleanup();
}

int writeData(uint8_t type, uint8_t* bytes, size_t size) {
    if (!connectionFiles.active) return -1;

    MappedFile mmf = connectionFiles.isClient ? connectionFiles.input : connectionFiles.output;

    StreamHeader* header = (StreamHeader*) mmf.map;
    size_t offset = header->offset;

    uint8_t* pointer = (uint8_t*) header + offset;

    if (offset + sizeof(DataHeader) + (sizeof(u_int8_t) * size) > mmf.size) {
        perror("Map buffer can not receive this large of data");
        return -1;
    }

    DataHeader* dataHeader = (DataHeader*) pointer;
    dataHeader->type = type;
    dataHeader->size = size;

    pointer = (uint8_t*) dataHeader + sizeof(DataHeader);
    memcpy(pointer, bytes, size);

    header->offset = offset + sizeof(DataHeader) + (size * sizeof(uint8_t));

    return 0;
}

int writeBytes(uint8_t* values, size_t size) {
    return writeData(1, values, size * sizeof(uint8_t));
}

int writeByte(uint8_t value) {
    return writeBytes(&value, 1);
}

int writeChars(char* values, size_t size) {
    return writeData(2, (uint8_t *) values, size * sizeof(char));
}

int writeChar(char value) {
    return writeChars(&value, 1);
}

int writeInts(int* values, size_t size) {
    return writeData(3, (uint8_t *) values, size * sizeof(int));
}

int writeInt(int value) {
    return writeInts(&value, 1);
}

int writeLongs(int64_t* values, size_t size) {
    return writeData(4, (uint8_t *) values, size * sizeof(int64_t));
}

int writeLong(int64_t value) {
    return writeLongs(&value, 1);
}

int writeFloats(float* values, size_t size) {
    return writeData(5, (uint8_t *) values, size * sizeof(float));
}

int writeFloat(float value) {
    return writeFloats(&value, 1);
}

int writeDoubles(double* values, size_t size) {
    return writeData(6, (uint8_t *) values, size * sizeof(double));
}

int writeDouble(double value) {
    return writeDoubles(&value, 1);
}

int flushWriteStream() {
    if (!connectionFiles.active) return -1;

    Schema schema = getSchema();

    MappedFile mmf = connectionFiles.isClient ? connectionFiles.input : connectionFiles.output;

    StreamHeader* header = (StreamHeader*) mmf.map;
    header->offset = sizeof(StreamHeader);

    uint8_t* pointer = (uint8_t*) header + sizeof(StreamHeader);
    uint8_t* bytes = connectionFiles.isClient ? schema.inputBytes : schema.outputBytes;
    int64_t* matrix = connectionFiles.isClient ? schema.inputMatrix : schema.outputMatrix;
    long matrixRows = connectionFiles.isClient ? schema.header->inputMatrixRows : schema.header->outputMatrixRows;
    long matrixCols = connectionFiles.isClient ? schema.header->inputMatrixCols : schema.header->outputMatrixCols;

    for (int i = 0; i < matrixRows; i++) {
        DataHeader* dataHeader = (DataHeader*) pointer;
        if (dataHeader->type != bytes[i]) {
            perror("Data Types do not match");
            return -1;
        }

        size_t varCount = 1;
        for (int j = 0; j < matrixCols; j++) {
            varCount *= matrix[i * matrixCols + j];
        }

        if (dataHeader->size != varCount * getSizeofType(dataHeader->type)) {
            perror("Size does not match");
            return -1;
        }

        pointer += sizeof(DataHeader) + dataHeader->size;
    }

    sem_t* postSem = connectionFiles.isClient ? connectionFiles.client.sem : connectionFiles.receiver.sem;
    sem_t* waitSem = connectionFiles.isClient ? connectionFiles.receiver.sem : connectionFiles.client.sem;
    sem_post(postSem);
    sem_wait(waitSem);

    if (getFlag() == false) {
        cleanup();
    }

    return 0;
}

int readData(uint8_t type, uint8_t* bytes, size_t size) {
    if (!connectionFiles.active) return -1;
    
    MappedFile mmf = connectionFiles.isClient ? connectionFiles.output : connectionFiles.input;

    StreamHeader* header = (StreamHeader*) mmf.map;
    size_t offset = header->offset;

    uint8_t* pointer = (uint8_t*) header + offset;

    DataHeader* dataHeader = (DataHeader*) pointer;

    if (dataHeader->type != type || dataHeader->size != size) {
        perror("Type or size of data header doesn't match current parameters");
        return -1;
    }
    
    pointer += sizeof(DataHeader);

    for (int i = 0; i < size; i++) {
        bytes[i] = pointer[i]; 
    }

    header->offset = offset + sizeof(DataHeader) + dataHeader->size;

    return 0;
}

int readBytes(uint8_t* values, size_t size) {
    return readData(1, values, size * sizeof(uint8_t));
}

uint8_t readByte() {
    uint8_t value;
    readBytes(&value, 1);
    return value;
}

int readChars(char* values, size_t size) {
    return readData(2, (uint8_t*) values, size * sizeof(char));
}

char readChar() {
    char value;
    readChars(&value, 1);
    return value;
}

int readInts(int* values, size_t size) {
    return readData(3, (uint8_t*) values, size * sizeof(int));
}

int readInt() {
    int value;
    readInts(&value, 1);
    return value;
}

int readLongs(int64_t* values, size_t size) {
    return readData(4, (uint8_t*) values, size * sizeof(int64_t));
}

int64_t readLong() {
    int64_t value;
    readLongs(&value, 1);
    return value;
}

int readFloats(float* values, size_t size) {
    return readData(5, (uint8_t*) values, size * sizeof(float));
}

float readFloat() {
    float value;
    readFloats(&value, 1);
    return value;
}

int readDoubles(double* values, size_t size) {
    return readData(6, (uint8_t*) values, size * sizeof(double));
}

double readDouble() {
    double value;
    readDoubles(&value, 1);
    return value;
}

int flushReadStream() {
    if (!connectionFiles.active) return -1;
    
    MappedFile mmf = connectionFiles.isClient ? connectionFiles.output : connectionFiles.input;

    StreamHeader* header = (StreamHeader*) mmf.map;
    header->offset = sizeof(StreamHeader);

    return 0;
}