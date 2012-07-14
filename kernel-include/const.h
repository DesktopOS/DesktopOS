/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Kernel constants
* Desktop Core Component
****************************************/

#ifndef CONST_H_131F182
#define CONST_H_131F182

typedef int Flags;
typedef unsigned handle;

#define FAILURE(x)					((x) < 0)
#define SUCCESS(x)					((x) >= 0)
#define SET_RETURN(x)				{SetError((x)); return 0;}
#define RETURN_FAILURE(x)			{int ret = (x); if (ret < 0) return ret;}
#define RETURN_FAILURE_STATUS(x)	{Status ret = (x); if (ret < 0) return ret;}
#define MIN(x,y)					((x) < (y) ? (x) : (y))
#define MAX(x,y)					((x) > (y) ? (x) : (y))

namespace Kernel
{
    enum Status
    {
        STATUS_END_OF_FILE = 1,
        STATUS_OK = 0,
        STATUS_NOT_FOUND = -1,
        STATUS_INVALID_FORMAT = -2,
        STATUS_UNRESOLVED_SYMBOL = -3,
        WAIT_FOR_OBJECT = 2,
        DIRECTORY_NOT_EMPTY = 3,
        STATUS_INVALID_PARAMETER = -4,
        INVALID_IMAGE = 5,
        STATUS_OUT_OF_MEMORY = 6,
        STATUS_NOT_IMPLEMENTED = -7,
        STATUS_INVALID_HANDLE = -8,
        OBJECT_IN_USE = 9,
        STATUS_READ_ERROR = -10,
        STATUS_WRITE_ERROR = -11,
        OUT_OF_RANGE = 12,
        STATUS_NOT_A_DIRECTORY = 13,
        NOT_A_FILESYSTEM = 14,
        INVALID_OBJECT_POINTER = 15,
        STATUS_INCORRECT_TYPE = -16,
        COULD_NOT_CREATE_DEVICE = 17,
        INVALID_NAME = 18,
        DUPLICATE_NAME = 19,
        DEVICE_ERROR = 20,
        INVALID_FILESYSTEM = 21,
        STATUS_INVALID_OBJECT = -22,
        NOT_A_FILE = 22,
        STATUS_ACCESS_DENIED = -23,
        STATUS_ALREADY_EXISTS = -24,
        STATUS_UNKNOWN = -25,
        WAIT_TIMED_OUT = -1,
        NO_WAITS = -2
    };

    namespace CreateObjectMode { enum Enum
    {
        OpenOnly = 1,
        CreateOnly = 2,
        OpenOrCreate = 3
    };}

    enum AttributeType
    {
        ATTRIBUTE_BUFFER_OVERFLOW = -2,
        ATTRIBUTE_NOT_FOUND = -1,
        INTEGER = 1,
        STRING = 2,
        DATA = 3,
        BOOLEAN = 4
    };

    enum MemoryFlags
    {
        NONE = 0,
        READ_ONLY = 1,
        ALLOW_USERMODE = 2,
        SMALL_PAGES = 4,
        LARGE_PAGES = 8,
        IMMEDIATE_ALLOCATION = 16,
        INVALID = 32,
        ALLOCATED = 64,
        COPY_ON_WRITE = 128,
        SHARED = 256
    };

    enum PermissionFlags
    {
        READ = 1,
        WRITE = 2,
        EXECUTE = 4
    };

    enum FileModes
    {
        FILE_READ = 1,
        FILE_WRITE = 2
    };

    enum FileFlags
    {
        FILE_CREATE_ONLY = 1,
        FILE_OPEN_ONLY = 2
    };

    enum SeekFlags
    {
        SEEK_CURRENT = 1,
        SEEK_BEGINNING = 2,
        SEEK_ENDING = 3
    };

    namespace CreateFlags { enum Enum
    {
        NotPersistent = 1,
        Directory = 2
    };}

    enum SysCall
    {
        DEBUG = 0,
        OB_OPEN = 1,
        MM_ALLOCATE_VIRTUAL_MEMORY = 2,
        OBJECT_WRITE = 3,
        PS_SLEEP = 4,
        THREAD_TERMINATE = 5,
        PS_GET_CURRENT_THREAD = 6,
        DEVICE_CONTROL = 7,
        CREATE_PROCESS = 8,
        OBJECT_READ = 9,
        OB_GET_CURRENT_DIRECTORY = 10,
        OB_CHANGE_DIRECTORY = 11,
        OBJECT_GET_NAME = 12,
        KE_SHUTDOWN = 13,
        PROCESS_TERMINATE = 14,
        PS_GET_CURRENT_PROCESS = 15,
        PS_GET_ERROR = 16,
        PROCESS_GET_WORKING_DIRECTORY = 17,
        PROCESS_GET_PARENT_PROCESS = 18,
        OBJECT_GET_NEXT_CHILD = 19,
        OBJECT_RESET = 20,
        TIMER_GET_TIME_REMAINING = 21,
        OB_DELETE = 22,
        PROCESS_GET_PROCESS_NAME = 23,
        PROCESS_GET_ARGUMENTS = 24,
        OBJECT_RESET_ATTRIBUTES = 25,
        OBJECT_GET_SIZE = 26,
        OBJECT_CLOSE = 27,
        PROCESS_GET_PRIORITY = 28,
        PROCESS_SET_PRIORITY = 29,
        THREAD_SET_PRIORITY = 30,
        THREAD_GET_PRIORITY = 31,
        THREAD_SUSPEND = 32,
        THREAD_RESUME = 33,
        THREAD_GET_ABSOLUTE_PRIORITY = 34,
        PROCESS_GET_PROCESSING_TIME = 35,
        PS_YIELD = 36,
        THREAD_GET_PROCESSING_TIME = 37,
        PS_LOAD_LIBRARY = 38,
        OB_GET_FULL_PATH = 39,
        OBJECT_GET_ATTRIBUTE = 40,
        OBJECT_GET_ATTRIBUTE_SIZE = 41,
        OBJECT_SET_ATTRIBUTE = 42,
        OBJECT_GET_NEXT_ATTRIBUTE = 43,
        PS_RESOLVE_SYMBOL = 44,
        PROCESS_GET_MEMORY_USAGE = 45,
        EVENT_GET_STATUS = 46,
        EVENT_SET_STATUS = 47,
        EVENT_PULSE = 48,
        OBJECT_WAIT = 49,
        KE_GET_UPTIME = 50,
        OB_WAIT_FOR_MULTIPLE_OBJECTS = 51,
        DEVICE_ATTACH = 52,
        OB_MOUNT = 53,
        PS_RESOLVE_SYMBOL_BY_NAME = 54,
        OBJECT_SET_NAME = 55,
        OBJECT_GET_ID = 56,
        SEMAPHORE_RELEASE = 57,
        KE_GET_CURRENT_TIME = 58,
        KE_GET_VERSION = 59,
        KE_GET_SYSTEM_INFORMATION = 60,
        MAPPING_MAP = 61,
        MM_FREE_VIRTUAL_MEMORY = 62,
        OBJECT_DELETE = 63,
        FILE_SEEK = 64,
        PS_SET_ERROR = 65,
        CREATE_DRIVER = 66,
        CREATE_OBJECT = 67,
        CREATE_THREAD = 68,
        CREATE_SEMAPHORE = 69
    };

    enum AttachPosition
    {
        ATTACH_TOP = 1,
        ATTACH_BOTTOM = 2
    };

    namespace ObjectType { enum Enum
    {
        Object = 1,
        Device = 2,
        Thread = 3,
        Timer = 4,
        Process = 5,
        Driver = 6,
        Link = 7,
        Event = 8,
        Semaphore = 9,
        Mapping = 10
    };}

    enum QueryType
    {
        QUERY_OPEN = 1,
        QUERY_GET_NEXT_CHILD = 2,
        QUERY_READ = 3,
        QUERY_WRITE = 4,
        QUERY_TRUNCATE = 5
    };

    enum Color
    {
        Black = 0,
        Blue = 0x0100,
        Green = 0x0200,
        Cyan = 0x0300,
        Red = 0x0400,
        Magenta = 0x0500,
        Brown = 0x0600,
        White = 0x0700,
        Grey = 0x0800,
        LightBlue = 0x0900,
        LightGreen = 0x0A00,
        LightCyan = 0x0B00,
        LightRed = 0x0C00,
        LightMagenta = 0x0D00,
        Yellow = 0x0E00,
        BrightWhite = 0x0F00
    };

    enum CacheControl
    {
        CACHE_RESET = 10000
    };

    enum ConsoleControl
    {
        CONSOLE_SET_COLOR = 1,
        CONSOLE_SET_BACKGROUND_COLOR = 2,
        CONSOLE_WRITE_AT_POSITION = 3,
        CONSOLE_CLEAR_SCREEN = 4,
        CONSOLE_WRITE_CHARACTER = 5,
        CONSOLE_HANDLE_CONTROL_CHARACTERS = 6
    };

    enum KeyboardControl
    {
        KEYBOARD_GET_CHARACTER = 1,
        KEYBOARD_SET_LIGHTS = 2,
        KEYBOARD_GET_LIGHTS = 3,
        KEYBOARD_ECHO_INPUT = 4,
        KEYBOARD_WAIT_FOR_ENTER = 5
    };

    enum ParallelControl
    {
        PARALLEL_READ_BITS = 1,
        PARALLEL_WRITE_BITS = 2
    };

    enum VideoControl
    {
        VIDEO_SET_GRAPHICS_MODE = 1,
        VIDEO_SET_PIXEL = 2,
        VIDEO_FILL_SCREEN = 3,
        VIDEO_GET_FRAMEBUFFER_ADDRESS = 4
    };
}

#endif
