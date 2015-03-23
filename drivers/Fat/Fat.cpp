/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT file system
 *   Desktop Core Driver
 **********************************************************/
#include <driver.h>
#include <io.h>
#include "Fat.h"
using namespace Drivers;
using namespace Kernel;

DriverRAII Fat::m_driver;

//--- Built-in driver support ---//
#define DriverDefaultClass Fat
DriverDefaultAddDevice;
DriverDefaultInitialize;
DriverDefaultNotify;
DriverDefaultQuery;
//-------------------------------//


Fat::Fat(DeviceRAII device)
{
    m_volume = Open<Device>(Path::GetParentPath(device->GetPath()));
    m_info.Parse(m_volume);
}

int Fat::ClusterToSector(const Info& info, int N)
{
    return (N - 2) * info.BPB_SecPerClus + info.FirstDataSector;
}

void Fat::InitializeDriver(DriverRAII driver)
{
    m_driver = driver;
}

void Fat::Notify(DeviceRAII volume)
{
    auto name = volume->GetPath();
    
    try
    {
        Info info;
        info.Parse(volume);

        DbgPrintf("'%s' is a valid FAT volume", name.c_str());
        
        name += "/Fat";

        Device::Info deviceInfo;
        deviceInfo.Driver = m_driver;
        deviceInfo.FullId = "Filesystem";

        auto mountPoint = Device::Create(name, deviceInfo, CreateObjectFlags::Directory);
        mountPoint->SetQueryHandler(mountPoint);
    }
    catch (InvalidFormatException)
    {
        DbgPrintf("'%s' is NOT a valid FAT volume", name.c_str());
    }
}

long long Fat::Query(IoRequest& request,
                     void* object,
                     Object::QueryType type,
                     void* buffer,
                     long long length,
                     long long start)
{
    switch (type)
    {
    case Object::QueryType::Open:
        {
            auto returnObject = reinterpret_cast<ObjectRAII*>(buffer);
            *returnObject = QueryOpen(reinterpret_cast<char*>(object));
            return 0;
        }

    default:
        throw NotImplementedException();
    }
}

ObjectRAII Fat::QueryOpen(const char* path)
{
    DbgPrintf("FAT query open for '%s'", path);
    throw NotImplementedException();
}

void Fat::Info::Parse(DeviceRAII volume)
{
    std::vector<char> bpb(512);
    volume->Read(&bpb[0], 512, 0);

    auto shortptr = reinterpret_cast<unsigned short*>(&bpb[17]);
    BPB_RootEntCnt = *shortptr;

    shortptr = reinterpret_cast<unsigned short*>(&bpb[11]);
    BPB_BytsPerSec = *shortptr;

    if (!IsPowerOf2(BPB_BytsPerSec) || (BPB_BytsPerSec < 512) || (BPB_BytsPerSec > 4096))
    {
        throw InvalidFormatException();
    }

    RootDirSectors = ((BPB_RootEntCnt * 32) + (BPB_BytsPerSec - 1)) / BPB_BytsPerSec;

    shortptr = reinterpret_cast<unsigned short*>(&bpb[22]);
    BPB_FATSz16 = *shortptr;

    auto intptr = reinterpret_cast<unsigned*>(&bpb[36]);
    BPB_FATSz32 = *intptr;

    if (BPB_FATSz16)
    {
        FATSz = BPB_FATSz16;
    }
    else
    {
        FATSz = BPB_FATSz32;
    }

    shortptr = reinterpret_cast<unsigned short*>(&bpb[14]);
    BPB_ResvdSecCnt = *shortptr;
    BPB_NumFATs = bpb[16];
    FirstDataSector = BPB_ResvdSecCnt + (BPB_NumFATs * FATSz) + RootDirSectors;
    BPB_SecPerClus = bpb[13];

    if (!IsPowerOf2(BPB_SecPerClus))
    {
        throw InvalidFormatException();
    }

    shortptr = reinterpret_cast<unsigned short*>(&bpb[19]);
    BPB_TotSec16 = *shortptr;

    auto BPB_Media = static_cast<unsigned char>(bpb[21]);
    if (!((BPB_Media == 0xf0) || (BPB_Media >= 0xf8)))
    {
        throw InvalidFormatException();
    }

    intptr = reinterpret_cast<unsigned*>(&bpb[32]);
    BPB_TotSec32 = *intptr;

    if (BPB_TotSec16)
    {
        TotSec = BPB_TotSec16;
    }
    else
    {
        TotSec = BPB_TotSec32;
    }
    DataSec = TotSec - (BPB_ResvdSecCnt + (BPB_NumFATs * FATSz) + RootDirSectors);
    CountofClusters = DataSec / BPB_SecPerClus;

    if (CountofClusters < 4085)
    {
        FatType = 12;
    }
    else if (CountofClusters < 65525)
    {
        FatType = 16;
    }
    else
    {
        FatType = 32;
    }

    intptr = reinterpret_cast<unsigned*>(&bpb[44]);
    BPB_RootClus = *intptr;

    if (FatType != 32)
    {
        FirstRootDirSecNum = BPB_ResvdSecCnt + (BPB_NumFATs * BPB_FATSz16);
    }
    else
    {
        FirstRootDirSecNum = ClusterToSector(*this, BPB_RootClus);
    }
}


/*
struct FileInfo
{
    char name[262];
    unsigned size;
    int cluster;
    int dirCluster;
    bool isDir;
    int dirOffset;
};

    dev->SetAttribute("$CLUSTER", (void*)SectorToCluster(info, info->FirstRootDirSecNum), INTEGER);
    return STATUS_OK;
}

int GetFileDirectoryInfo(const FatInfo* info, int N, const char* name, FileInfo* entry)
{
    int lfnIdx;
    char* tempUpper = new char[262];
    int i=0;
    unsigned char* buf = new unsigned char[info->BPB_SecPerClus*info->BPB_BytsPerSec];
    char* lfn = new char[262];
    char* lfnUpper = new char[262];
    lfn[0] = 0;
    char buf2[13];
    char fatName[13];
    int eof;
    if (info->FatType == 32)
        eof = 0xFFFFFF8;
    else if (info->FatType == 16)
        eof = 0xFFF8;
    else
        eof = 0xFF8;
    int currentSector, currentCluster = 0;

    if (N < 0 && info->FatType != 32)               // Root dir
    {
        currentSector = info->FirstRootDirSecNum;
        currentCluster = SectorToCluster(info, currentSector);
        //DbgPrintf("GetFileDirectoryInfo currentSector %d, currentCluster %d, ClusterToSector %d", currentSector, currentCluster, ClusterToSector(info, currentCluster));
    }
    else
    {
        currentCluster = N;
        currentSector = ClusterToSector(info, N);
    }

    ToUppercase(tempUpper, name);

    while (true)
    {
        //DbgPrintf("GetFileDirectoryInfo currentCluster %d, currentSector %d", currentCluster, currentSector);
        info->drive->Read((char*)buf, info->BPB_SecPerClus * 512, currentSector * 512);
        //DbgPrintf("GetFileDirectoryInfo buf '%s'", buf);

        for (int x=0; x<info->BPB_BytsPerSec * info->BPB_SecPerClus; x+=32)
        {
            if (buf[x] == 0)
            {
                //DbgPrintf("GetFileDirectoryInfo exiting after buf[%d] == 0", x);
                delete[] tempUpper;
                delete[] lfn;
                delete[] lfnUpper;
                delete[] buf;
                return -1;
            }
            if (buf[x] == 0xE5)
            {
                //DbgPrintf("GetFileDirectoryInfo found 0xE5 at %d", x);
                continue;
            }
            if ((unsigned char)*(buf+x+11) == 15)
            {
                lfnIdx = ((buf[x] & 0x2f) - 1) * 13;
                lfn[lfnIdx++] = buf[x+1];       // 1
                lfn[lfnIdx++] = buf[x+3];
                lfn[lfnIdx++] = buf[x+5];
                lfn[lfnIdx++] = buf[x+7];
                lfn[lfnIdx++] = buf[x+9];       // 5
                lfn[lfnIdx++] = buf[x+14];
                lfn[lfnIdx++] = buf[x+16];
                lfn[lfnIdx++] = buf[x+18];
                lfn[lfnIdx++] = buf[x+20];
                lfn[lfnIdx++] = buf[x+22];      // 10
                lfn[lfnIdx++] = buf[x+24];
                lfn[lfnIdx++] = buf[x+28];
                lfn[lfnIdx++] = buf[x+30];

                if (buf[x] & 0x40)
                {
                    lfn[lfnIdx] = 0;
                    //DbgPrintf("GetFileDirectoryInfo lfn '%s'", lfn);
                }
            }
            else if ((unsigned char)buf[x] != 0xe5 && buf[x+11] != 8)
            {
                if (lfn[0])
                {
                    ToUppercase(lfnUpper, lfn);
                    //DbgPrintf("GetFileDirectoryInfo lfnUpper '%s', tempUpper '%s'", lfnUpper, tempUpper)
                    if (CompareString(lfnUpper, tempUpper))
                    {
                        unsigned h2 = (unsigned char)*(buf+x+21);
                        unsigned h = (unsigned char)*(buf+x+20);
                        unsigned l2 = (unsigned char)*(buf+x+27);
                        unsigned l = (unsigned char)*(buf+x+26);
                        unsigned cluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
                        cluster &= 0xFFFFFFF;

                        if (entry)
                        {
                            entry->cluster = cluster;
                            entry->dirCluster = currentCluster;
                            CopyString(entry->name, lfn, 262);
                            if ((unsigned char)*(buf+x+11) & 16)
                                entry->isDir = true;
                            else
                            {
                                entry->isDir = false;
                                unsigned h2 = (unsigned char)*(buf+x+31);
                                unsigned h = (unsigned char)*(buf+x+30);
                                unsigned l2 = (unsigned char)*(buf+x+29);
                                unsigned l = (unsigned char)*(buf+x+28);
                                entry->size = (h2<<24) + (h<<16) + (l2<<8) + l;
                            }
                            entry->dirOffset = x;
                        }

                        delete[] tempUpper;
                        delete[] lfn;
                        delete[] lfnUpper;
                        delete[] buf;
                        return cluster;
                    }
                    lfn[0] = 0;
                }

                for (int y=0; y<11; y++)
                    buf2[y] = buf[x+y];
                DOStoFilename(fatName, buf2);
                //DbgPrintf("GetFileDirectoryInfo fatName '%s', tempUpper '%s'", fatName, tempUpper);
                if (CompareString(tempUpper, fatName))
                {
                    unsigned h2 = (unsigned char)*(buf+x+21);
                    unsigned h = (unsigned char)*(buf+x+20);
                    unsigned l2 = (unsigned char)*(buf+x+27);
                    unsigned l = (unsigned char)*(buf+x+26);
                    unsigned cluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
                    //DbgPrintf("GetFileDirectoryInfo cluster %d", cluster);
                    cluster &= 0xFFFFFFF;

                    if (entry)
                    {
                        entry->cluster = cluster;
                        entry->dirCluster = currentCluster;
                        CopyString(entry->name, fatName, 262);
                        if ((unsigned char)*(buf+x+11) & 16)
                            entry->isDir = true;
                        else
                        {
                            entry->isDir = false;
                            unsigned h2 = (unsigned char)*(buf+x+31);
                            unsigned h = (unsigned char)*(buf+x+30);
                            unsigned l2 = (unsigned char)*(buf+x+29);
                            unsigned l = (unsigned char)*(buf+x+28);
                            entry->size = (h2<<24) + (h<<16) + (l2<<8) + l;
                        }
                        entry->dirOffset = x;
                    }

                    delete[] tempUpper;
                    delete[] lfn;
                    delete[] lfnUpper;
                    delete[] buf;
                    return cluster;
                }
            }
        }

        if (N < 0 && info->FatType != 32)
        {
            i++;
            currentSector++;
            currentCluster++;
            if (i >= info->BPB_RootEntCnt)
            {
                delete[] tempUpper;
                delete[] lfn;
                delete[] lfnUpper;
                delete[] buf;
                return -1;
            }
        }
        else
        {
            currentCluster = GetNextCluster(info, currentCluster);
            if (currentCluster >= eof)
            {
                delete[] tempUpper;
                delete[] lfn;
                delete[] lfnUpper;
                delete[] buf;
                return -1;
            }
            else
            {
                currentSector = ClusterToSector(info, currentCluster);
            }
        }
    }

    return -1;
}

DriverExport fileoffset Query(IoRequest* ioreq, void* path, QueryType type, void* buffer, fileoffset length, fileoffset start)
{
    Device* device = ioreq->device;
    FatInfo* info = (FatInfo*)(ioreq->device->extra);

    int eof;
    if (info->FatType == 32)
        eof = 0xFFFFFF8;
    else if (info->FatType == 16)
        eof = 0xFFF8;
    else
        eof = 0xFF8;

    if (type == QUERY_READ)
    {
        if (!buffer) {
            return STATUS_INVALID_PARAMETER;
        }

        if (((Object*)path)->canHaveChildren)
        {
            return STATUS_NOT_IMPLEMENTED;
        }

        int clus;
        ((Object*)path)->GetAttribute("$CLUSTER", &clus, 0);
        int sect = ClusterToSector(info, clus);
        char* tempbuf = new char[((Object*)path)->GetSize()+info->BPB_SecPerClus*512];

        info->drive->Read(tempbuf, info->BPB_SecPerClus * 512, sect * 512);
        int o = info->BPB_SecPerClus*512;
        while ((clus = GetNextCluster(info, clus)) < eof)
        {
            sect = ClusterToSector(info, clus);
            info->drive->Read((tempbuf+o), info->BPB_SecPerClus * 512, sect * 512);
            o += info->BPB_SecPerClus*512;
        }
        int n=0;
        if (length == -1 || length > ((Object*)path)->GetSize())
            length = ((Object*)path)->GetSize();
        char* buf = (char*)buffer;
        for (unsigned i=start; i<(start+length); i++)
            buf[n++] = tempbuf[i];
        delete[] tempbuf;
        return length;
    }
    else if (type == QUERY_TRUNCATE)
    {
        //DbgPrintf("QUERY_TRUNCATE %s", ((Object*)path)->name);
        int dirCluster;
        ((Object*)path)->GetAttribute("$DIRCLUSTER", &dirCluster, 0);
        //DbgPrintf("QUERY_TRUNCATE %s, dirCluster %d", ((Object*)path)->name, dirCluster);
        if (!dirCluster)
            return 0;

        FileInfo* entry = new FileInfo;
        int cluster = GetFileDirectoryInfo(info, dirCluster, ((Object*)path)->name, entry);
        //DbgPrintf("QUERY_TRUNCATE cluster %d", cluster);
        if (cluster == -1 || cluster == 0 || cluster >= eof || length >= entry->size)
            return STATUS_OK;

        if (info->FatType == 12)
        {
            char* tempbuf = new char[info->BPB_BytsPerSec * info->BPB_SecPerClus];
            int sector = ClusterToSector(info, entry->dirCluster);
            info->drive->Read(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec * info->BPB_SecPerClus);
            unsigned short* bufptr = (unsigned short*)(tempbuf + entry->dirOffset + 20);
            *bufptr = 0;
            bufptr = (unsigned short*)(tempbuf + entry->dirOffset + 26);
            //DbgPrintf("QUERY_TRUNCATE loCluster %d", *bufptr);
            *bufptr = 0xFFF;
            unsigned* sizeptr = (unsigned*)(tempbuf + entry->dirOffset + 28);
            //DbgPrintf("QUERY_TRUNCATE size %d", *sizeptr);
            *sizeptr = 0;
            info->drive->Write(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec * info->BPB_SecPerClus);

            while (cluster < eof)
            {
                cluster = GetNextCluster(info, cluster, true);
            }

            delete[] tempbuf;
        }

        return STATUS_OK;
    }
    else if (type == QUERY_WRITE)
    {
        if (!buffer) {
            return STATUS_INVALID_PARAMETER;
        }
        char* buf = (char*)buffer;

        if (length < -1)
            return STATUS_INVALID_PARAMETER;

        int dirCluster;
        ((Object*)path)->GetAttribute("$DIRCLUSTER", &dirCluster, 0);
        if (!dirCluster)
            return STATUS_INVALID_OBJECT;

        FileInfo* entry = new FileInfo;
        int cluster = GetFileDirectoryInfo(info, dirCluster, ((Object*)path)->name, entry);
        if (cluster == -1)
            return STATUS_INVALID_OBJECT;

        fileoffset i = info->BPB_BytsPerSec * info->BPB_SecPerClus;
        fileoffset secstart = -1;
        int bufoffset = 0;
        int sector;
        int oldCluster = cluster;
        fileoffset origLength = length;
        char* tempbuf = new char[info->BPB_BytsPerSec * info->BPB_SecPerClus];
        do
        {
            //DbgPrintf("QUERY_WRITE oldCluster %d", oldCluster);
            // We must allocate a new cluster
            if (cluster >= eof)
            {
                cluster = AllocateNextCluster(info, oldCluster);
                //DbgPrintf("QUERY_WRITE AllocateNextCluster %d", cluster);
                if (!cluster)
                {
                    delete[] tempbuf;
                    return STATUS_WRITE_ERROR;
                }
            }

            // If the start of our write is beyond the current sector, go to the next sector
            if (start >= i)
            {
                cluster = GetNextCluster(info, cluster);
                continue;
            }

            // If our current sector start position has not been set, set it now
            if (secstart == -1)
            {
                unsigned temp = (unsigned)start;
                secstart = temp % (info->BPB_BytsPerSec * info->BPB_SecPerClus);
            }

            sector = ClusterToSector(info, cluster);

            // If we are writing at least to the end of the sector
            if (length >= info->BPB_BytsPerSec * info->BPB_SecPerClus)
            {
                // and starting at the beginning of the sector
                if (secstart == 0)
                {
                    info->drive->Write(buf + bufoffset, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
                    bufoffset += (info->BPB_BytsPerSec * info->BPB_SecPerClus);
                    length -= info->BPB_BytsPerSec * info->BPB_SecPerClus;
                    //DbgPrintf("QUERY_WRITE new length %lld", length);
                }
                else
                {
                    info->drive->Read(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
                    memcpy(tempbuf + secstart, buf + bufoffset, info->BPB_BytsPerSec * info->BPB_SecPerClus - secstart);
                    bufoffset += (info->BPB_BytsPerSec * info->BPB_SecPerClus - secstart);
                    //DbgPrintf("QUERY_WRITE length %lld", length);
                    length -= (info->BPB_BytsPerSec * info->BPB_SecPerClus - secstart);
                    //DbgPrintf("QUERY_WRITE new length %lld", length);
                    info->drive->Write(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
                }
            }

            // otherwise...
            else
            {
                info->drive->Read(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
                memcpy(tempbuf + secstart, buf + bufoffset, length - secstart);
                bufoffset += length - secstart;
                length = 0;
                info->drive->Write(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
            }

            secstart = 0;
            oldCluster = cluster;
            cluster = GetNextCluster(info, cluster);
            //DbgPrintf("QUERY_WRITE Upcoming cluster %d, length %lld", cluster, length);
        } while (length > 0);

        if (start + origLength > entry->size)
        {
            sector = ClusterToSector(info, entry->dirCluster);
            info->drive->Read(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
            unsigned* sizeptr = (unsigned*)(tempbuf + entry->dirOffset + 28);
            *sizeptr = start + origLength;
            ((Object*)path)->size = start + origLength;
            info->drive->Write(tempbuf, info->BPB_BytsPerSec * info->BPB_SecPerClus, sector * info->BPB_BytsPerSec);
        }

        delete[] tempbuf;
        return origLength;
    }
    else if (type == QUERY_GET_NEXT_CHILD)
    {
        if (!buffer) {
            return STATUS_INVALID_PARAMETER;
        }

        int currentCluster, currentSector;
        unsigned char* buf = new unsigned char[info->BPB_SecPerClus*512];
        char* lfn = new char[262];
        lfn[0] = 0;
        char buf2[13];
        char fatName[13];
        int idx = 0, lfnIdx;
        ((Object*)path)->GetAttribute("$CLUSTER", &currentCluster, 0);

        do
        {
            currentSector = ClusterToSector(info, currentCluster);
            info->drive->Read((char*)buf, info->BPB_SecPerClus * 512, currentSector * 512);
            //DbgPrintf("Next child sector 0x%x 0x%x 0x%x, current sector %d", buf[0], buf[1], buf[2], currentSector);

            for (int x=0; x<512*info->BPB_SecPerClus; x+=32)
            {
                if (buf[x] == 0)
                {
                    delete[] lfn;
                    delete[] buf;
                    return STATUS_END_OF_FILE;
                }
                if (buf[x] == 0xE5)
                {
                    continue;
                }
                if ((unsigned char)*(buf+x+11) == 15)
                {
                    if (idx == length)
                    {
                        lfnIdx = ((buf[x] & 0x2f) - 1) * 13;
                        lfn[lfnIdx++] = buf[x+1];       // 1
                        lfn[lfnIdx++] = buf[x+3];
                        lfn[lfnIdx++] = buf[x+5];
                        lfn[lfnIdx++] = buf[x+7];
                        lfn[lfnIdx++] = buf[x+9];       // 5
                        lfn[lfnIdx++] = buf[x+14];
                        lfn[lfnIdx++] = buf[x+16];
                        lfn[lfnIdx++] = buf[x+18];
                        lfn[lfnIdx++] = buf[x+20];
                        lfn[lfnIdx++] = buf[x+22];      // 10
                        lfn[lfnIdx++] = buf[x+24];
                        lfn[lfnIdx++] = buf[x+28];
                        lfn[lfnIdx++] = buf[x+30];

                        if (buf[x] & 0x40)
                            lfn[lfnIdx] = 0;
                    }
                }
                else if ((unsigned char)buf[x] != 0xe5 && buf[x] != '.' && buf[x+11] != 8)
                {
                    if (idx == length)
                    {
                        if ((unsigned char)*(buf+x+11) & 16)
                        {
                            unsigned h2 = (unsigned char)*(buf+x+21);
                            unsigned h = (unsigned char)*(buf+x+20);
                            unsigned l2 = (unsigned char)*(buf+x+27);
                            unsigned l = (unsigned char)*(buf+x+26);
                            currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
                            currentCluster &= 0xFFFFFFF;

                            Object* dir = new Object(0, DIRECTORY | NOT_PERSISTENT);
                            if (lfn[0])
                                dir->SetName(lfn);
                            else
                            {
                                for (int y=0; y<11; y++)
                                    buf2[y] = buf[x+y];
                                DOStoFilename(fatName, buf2, (char)*(buf+12));
                                dir->SetName(fatName);
                            }
                            dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
                            dir->query = device;
                            dir->persistent = false;
                            delete[] buf;
                            delete[] lfn;
                            //DbgPrintf("Returning next child directory '%s'", dir->name);
                            *(Object**)buffer = dir;
                            return STATUS_OK;
                        }

                        unsigned h2 = (unsigned char)*(buf+x+31);
                        unsigned h = (unsigned char)*(buf+x+30);
                        unsigned l2 = (unsigned char)*(buf+x+29);
                        unsigned l = (unsigned char)*(buf+x+28);
                        unsigned size = (h2<<24) + (h<<16) + (l2<<8) + l;
                        h2 = (unsigned char)*(buf+x+21);
                        h = (unsigned char)*(buf+x+20);
                        l2 = (unsigned char)*(buf+x+27);
                        l = (unsigned char)*(buf+x+26);
                        currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
                        currentCluster &= 0xFFFFFFF;

                        Object* file = new Object(0, NOT_PERSISTENT);
                        if (lfn[0])
                            file->SetName(lfn);
                        else
                        {
                            for (int y=0; y<11; y++)
                                buf2[y] = buf[x+y];
                            DOStoFilename(fatName, buf2, (char)*(buf+12));
                            file->SetName(fatName);
                        }
                        file->size = size;
                        file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
                        file->query = device;
                        delete[] buf;
                        delete[] lfn;
                        //DbgPrintf("Returning next child file '%s'", file->name);
                        *(Object**)buffer = file;
                        return STATUS_OK;
                    }

                    idx++;
                }
            }
        }
        while ((currentCluster = GetNextCluster(info, currentCluster)) < eof);
    }
    else if (type == QUERY_OPEN)
    {
        //DbgPrintf("QUERY_OPEN");
        if (!buffer) {
            return STATUS_INVALID_PARAMETER;
        }

        char ch;
        int i = 0, t = 0;
        char* temp = new char[262];
        int currentSector = info->FirstRootDirSecNum;
        int currentCluster = SectorToCluster(info, currentSector);
        char* pth = (char*)path;
        FileInfo* entry = new FileInfo;
        DbgPrintf("Opening '%s', current cluster %d, current sector %d", pth, currentCluster, currentSector);

        while ((ch = pth[i++]))
        {
            if (ch == '/')
            {
                temp[t] = 0;
                t = 0;
                currentCluster = GetFileDirectoryInfo(info, currentCluster, temp);
                //DbgPrintf("Opening path segment '%s', current cluster %d", temp, currentCluster);

                if (currentCluster == -1)
                {
                    delete[] temp;
                    delete entry;
                    return STATUS_NOT_FOUND;
                }
            }
            else
                temp[t++] = ch;
        }

        temp[t] = 0;
        if (GetFileDirectoryInfo(info, currentCluster, temp, entry) == -1)
        {
            //DbgPrintf("QUERY_OPEN GetFileDirectoryInfo==-1");
            delete[] temp;
            delete entry;
            return STATUS_NOT_FOUND;
        }

        Object* file = new Object(0, NOT_PERSISTENT | DIRECTORY);
        file->SetName(entry->name);
        //DbgPrintf("Preparing to set $CLUSTER");
        file->SetAttribute("$CLUSTER", (void*)entry->cluster, INTEGER);
        //DbgPrintf("Preparing to set $DIRCLUSTER");
        file->SetAttribute("$DIRCLUSTER", (void*)entry->dirCluster, INTEGER);
        file->query = device;

        if (!entry->isDir)
        {
            file->size = entry->size;
            file->canHaveChildren = false;
        }

        //DbgPrintf("Successfully opened '%s'", entry->name);
        delete[] temp;
        delete entry;
        *(Object**)buffer = file;
        return STATUS_OK;
    }

    return STATUS_NOT_IMPLEMENTED;
}


int ClusterToSector(const FatInfo* info, int N)
{
    return ((N - 2) * info->BPB_SecPerClus) + info->FirstDataSector;
}

char* DOStoFilename(char* dest, const char* src, bool lowercase)
{
    int n=0;
    for (int i=0; i<8; i++)
    {
        if (src[i] != ' ')
            dest[n++] = src[i];
    }

    bool ext = false;
    for (int i=8; i<11; i++)
    {
        if (src[i] != ' ')
        {
            if (!ext)
            {
                dest[n++] = '.';
                ext = true;
            }
            dest[n++] = src[i];
        }
    }
    dest[n] = 0;
    if (lowercase)
        ToLowercase(dest, dest);
    return dest;
}

int SectorToCluster(const FatInfo* info, int N)
{
    return ((N - info->FirstDataSector) / info->BPB_SecPerClus) + 2;
}

int AllocateNextCluster(const FatInfo* info, int N)
{
    if (info->FatType == 12)
    {
        int nextCluster = GetFreeCluster(info);
        //DbgPrintf("GetFreeCluster %d", nextCluster);
        if (!nextCluster)
            return 0;
        char* buffer = new char[1024];

        int FATOffset = N + (N / 2);
        int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
        int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
        info->drive->Read(buffer, info->BPB_BytsPerSec * info->BPB_SecPerClus * 2, ThisFATSecNum * 512);
        unsigned short FAT12ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
        FAT12ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
        unsigned short* bufptr = (unsigned short*)(buffer + ThisFATEntOffset);
        if (N & 0x0001)
        {
            *bufptr = (BigToLittleEndian12(nextCluster) << 4) | ((unsigned short)*(buffer+ThisFATEntOffset) & 0xF);
        }
        else
        {
            *bufptr = BigToLittleEndian12(nextCluster) | ((unsigned short)*(buffer+ThisFATEntOffset) & 0xF000);
        }

        for (int i=0; i<info->BPB_NumFATs; i++)
        {
            info->drive->Write(buffer, info->BPB_BytsPerSec * info->BPB_SecPerClus * 2, (ThisFATSecNum + i * info->BPB_FATSz16) * info->BPB_BytsPerSec);
        }
        delete[] buffer;
        return nextCluster;
    }

    return 0;
}

unsigned short BigToLittleEndian12(int N)
{
    unsigned char high = (N & 0xF00) >> 8;
    unsigned short result = (N & 0xFF) << 4;
    return result | high;
    return (unsigned short)N;
};

int GetFreeCluster(const FatInfo* info)
{
    if (info->FatType == 12)
    {
        char* buffer = new char[info->BPB_BytsPerSec * 3];
        int ThisFATSecNum = info->BPB_ResvdSecCnt;

        do
        {
            info->drive->Read(buffer, info->BPB_BytsPerSec * 3, ThisFATSecNum * info->BPB_BytsPerSec);
            for (int N=0; N<1024; N++)
            {
                int ThisFATEntOffset = N + (N / 2);
                unsigned short FAT12ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
                FAT12ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
                if (N & 0x0001)
                    FAT12ClusEntryVal = FAT12ClusEntryVal >> 4;
                else
                    FAT12ClusEntryVal = FAT12ClusEntryVal & 0x0FFF;

                if (!FAT12ClusEntryVal)
                {
                    unsigned short* bufptr = (unsigned short*)(buffer+ThisFATEntOffset);
                    if (N & 0x0001)
                    {
                        *bufptr |= 0xFFF0;
                    }
                    else
                    {
                        *bufptr |= 0xFFF;
                    }

                    for (int i=0; i<info->BPB_NumFATs; i++)
                    {
                        info->drive->Write(buffer, info->BPB_BytsPerSec * 3, (ThisFATSecNum + i * info->BPB_FATSz16) * info->BPB_BytsPerSec);
                    }

                    delete[] buffer;
                    return (ThisFATSecNum - info->BPB_ResvdSecCnt) * info->BPB_BytsPerSec + N;
                }
            }
            ThisFATSecNum++;
        } while (ThisFATSecNum - info->BPB_ResvdSecCnt < info->BPB_FATSz16);

        delete[] buffer;
    }

    return 0;
}

int GetNextCluster(const FatInfo* info, int N, bool setToFree)
{
    if (info->FatType == 12)
    {
        char* buffer = new char[1024];

        int FATOffset = N + (N / 2);
        int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
        int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
        info->drive->Read(buffer, info->BPB_BytsPerSec * info->BPB_SecPerClus * 2, ThisFATSecNum * info->BPB_BytsPerSec * info->BPB_SecPerClus);
        unsigned short FAT12ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
        FAT12ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
        unsigned short* bufptr = (unsigned short*)(buffer+ThisFATEntOffset);
        if (N & 0x0001)
        {
            FAT12ClusEntryVal = FAT12ClusEntryVal >> 4;
            if (setToFree)
                *bufptr &= 0xF;
        }
        else
        {
            FAT12ClusEntryVal = FAT12ClusEntryVal & 0x0FFF;
            if (setToFree)
                *bufptr &= 0xF000;
        }
        if (setToFree)
        {
            info->drive->Write(buffer, info->BPB_BytsPerSec * info->BPB_SecPerClus * 2, ThisFATSecNum * info->BPB_BytsPerSec * info->BPB_SecPerClus);
        }
        delete[] buffer;
        return FAT12ClusEntryVal;
    }
    else if (info->FatType == 16)
    {
        char* buffer = new char[512];

        int FATOffset = N * 2;
        int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
        int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
        info->drive->Read(buffer, 512, ThisFATSecNum * 512);
        unsigned short FAT16ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
        FAT16ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
        delete[] buffer;
        return FAT16ClusEntryVal;
    }
    else
    {
        char* buffer = new char[512];

        int FATOffset = N * 4;
        int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
        int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
        info->drive->Read(buffer, 512, ThisFATSecNum * 512);
        unsigned FAT32ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
        FAT32ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
        FAT32ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+2))<<16;
        FAT32ClusEntryVal += (((unsigned char)*(buffer+ThisFATEntOffset+3))<<24);
        FAT32ClusEntryVal &= 0xFFFFFFF;
        delete[] buffer;
        return FAT32ClusEntryVal;
    }
}
*/