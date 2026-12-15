#include "storage.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>

static const esp_partition_t *part = nullptr;
static StorageInfo st{};

static constexpr esp_partition_subtype_t SUBTYPE = esp_partition_subtype_t(0x40);

bool storageRead(uint32_t index, LogRecord &r)
{
    if (!part || index >= st.capacity) return false;
    return esp_partition_read(part, size_t(index) * sizeof(LogRecord), &r, sizeof(r)) == ESP_OK;
}

static void scan()
{
    st.used = st.valid = st.corrupted = 0;
    st.lastSession = 0;
    LogRecord r;
    // Journal en ajout seul : le premier emplacement entierement efface marque la fin.
    for (uint32_t i = 0; i < st.capacity; ++i) {
        if (!storageRead(i, r) || recordBlank(r)) break;
        ++st.used;
        if (recordValid(r)) {
            ++st.valid;
            if (r.session > st.lastSession) st.lastSession = r.session;
        } else {
            ++st.corrupted;
        }
        if ((i & 511) == 511) vTaskDelay(1);
    }
}

bool storageInit(StorageInfo &info)
{
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, SUBTYPE, "marche");
    if (!part) return false;
    st = StorageInfo{};
    st.capacity = part->size / sizeof(LogRecord);
    scan();
    info = st;
    return true;
}

bool storageAppend(const LogRecord &r)
{
    if (!part || st.used >= st.capacity) return false;
    if (esp_partition_write(part, size_t(st.used) * sizeof(LogRecord), &r, sizeof(r)) != ESP_OK) {
        ++st.used;              // emplacement abime : on passe au suivant
        ++st.corrupted;
        return false;
    }
    ++st.used;
    ++st.valid;
    if (r.session > st.lastSession) st.lastSession = r.session;
    return true;
}

bool storageErase(void (*progress)(unsigned percent))
{
    if (!part) return false;
    const size_t block = 64 * 1024;   // effacement par blocs de 64 ko, avec progression
    for (size_t off = 0; off < part->size; off += block) {
        const size_t len = (part->size - off) < block ? (part->size - off) : block;
        if (esp_partition_erase_range(part, off, len) != ESP_OK) return false;
        if (progress) progress(unsigned((off + len) * 100 / part->size));
        vTaskDelay(1);
    }
    scan();
    return true;
}

const StorageInfo &storageInfo() { return st; }
