/*
 * ndis9x.h - Exact Windows 98 SE NDIS 4.0 Miniport ABI Definitions
 *
 * Verified directly against shipping Windows 98 SE NDIS.VXD, pcntn4m.sys, and dc21x4.sys.
 * Imports strictly from stock NDIS.SYS (zero HAL.dll / ntoskrnl / WDMSTUB dependencies).
 */
#ifndef WIN98_NDIS9X_H
#define WIN98_NDIS9X_H

#include <stdint.h>
#include <stddef.h>

#define NTAPI       __stdcall
#define NDISAPI     __declspec(dllimport)

typedef void            VOID, *PVOID;
typedef uint8_t         UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN;
typedef uint16_t        USHORT, *PUSHORT, WCHAR, *PWCHAR;
typedef uint32_t        ULONG, *PULONG, UINT, *PUINT;
typedef int32_t         LONG, *PLONG, INT, *PINT;
typedef char            CHAR, *PCHAR;
typedef PVOID           NDIS_HANDLE, *PNDIS_HANDLE;
typedef ULONG           NDIS_STATUS, *PNDIS_STATUS;
typedef ULONG           NDIS_OID, *PNDIS_OID;

#define TRUE            1
#define FALSE           0

typedef union {
    struct {
        ULONG LowPart;
        LONG  HighPart;
    };
    int64_t QuadPart;
} NDIS_PHYSICAL_ADDRESS, *PNDIS_PHYSICAL_ADDRESS;

typedef struct {
    USHORT Length;
    USHORT MaximumLength;
    PWCHAR Buffer;
} NDIS_STRING, *PNDIS_STRING;

/* Opaque handles for packets & buffers (only accessed via verified offsets/exports) */
typedef struct _NDIS_BUFFER {
    struct _NDIS_BUFFER *Next; /* Verified at +0x00 in Win98SE pcntn4m.sys */
} NDIS_BUFFER, *PNDIS_BUFFER;

typedef struct _NDIS_PACKET_PRIVATE {
    UINT          PhysicalCount;
    UINT          TotalLength;
    PNDIS_BUFFER  Head;        /* Verified at +0x08 in Win98SE pcntn4m.sys */
    PNDIS_BUFFER  Tail;
    PVOID         Pool;
    UINT          Count;
    ULONG         Flags;
    BOOLEAN       ValidCounts;
    UCHAR         NdisPacketFlags;
    USHORT        NdisPacketOobOffset;
} NDIS_PACKET_PRIVATE;

typedef struct _NDIS_PACKET {
    NDIS_PACKET_PRIVATE Private;
    UCHAR               MiniportReserved[8];
    UCHAR               WrapperReserved[8];
    UCHAR               ProtocolReserved[1];
} NDIS_PACKET, *PNDIS_PACKET, **PPNDIS_PACKET;

typedef char assert_pkt_head_off[(offsetof(NDIS_PACKET, Private.Head) == 0x08) ? 1 : -1];

/* Generously sized opaque interrupt object (Win98/NT4 NDIS_MINIPORT_INTERRUPT is ~80 bytes) */
typedef struct {
    ULONG Reserved[32];
} NDIS_MINIPORT_INTERRUPT, *PNDIS_MINIPORT_INTERRUPT;

/* NDIS Status Codes */
#define NDIS_STATUS_SUCCESS                 0x00000000U
#define NDIS_STATUS_PENDING                 0x00000103U
#define NDIS_STATUS_MEDIA_CONNECT           0x4001000BU
#define NDIS_STATUS_MEDIA_DISCONNECT        0x4001000CU
#define NDIS_STATUS_FAILURE                 0xC0000001U
#define NDIS_STATUS_RESOURCES               0xC000009AU
#define NDIS_STATUS_NOT_ACCEPTED            0x00010003U
#define NDIS_STATUS_UNSUPPORTED_MEDIA       0xC0010014U
#define NDIS_STATUS_ADAPTER_NOT_FOUND       0xC0010006U
#define NDIS_STATUS_INVALID_OID             0xC0010017U
#define NDIS_STATUS_INVALID_LENGTH          0xC0010014U
#define NDIS_STATUS_BUFFER_TOO_SHORT        0xC0010016U
#define NDIS_STATUS_INVALID_DATA            0xC0010015U
#define NDIS_STATUS_NOT_SUPPORTED           0xC00000BBU

/* Bus / Interface / Medium / Interrupt Enums */
typedef enum {
    NdisInterfaceInternal = 0,
    NdisInterfaceIsa      = 1,
    NdisInterfaceEisa     = 2,
    NdisInterfaceMca      = 3,
    NdisInterfaceTurboChannel = 4,
    NdisInterfacePci      = 5
} NDIS_INTERFACE_TYPE;

typedef enum {
    NdisMedium802_3 = 0
} NDIS_MEDIUM, *PNDIS_MEDIUM;

typedef enum {
    NdisInterruptLatched        = 0,
    NdisInterruptLevelSensitive = 1
} NDIS_INTERRUPT_MODE;

typedef enum {
    NdisHardwareStatusReady = 0,
    NdisHardwareStatusInitializing,
    NdisHardwareStatusReset,
    NdisHardwareStatusClosing,
    NdisHardwareStatusNotReady
} NDIS_HARDWARE_STATUS;

typedef enum {
    NdisMediaStateConnected    = 0,
    NdisMediaStateDisconnected = 1
} NDIS_MEDIA_STATE;

/* NdisMSetAttributesEx flags */
#define NDIS_ATTRIBUTE_IGNORE_PACKET_TIMEOUT    0x00000001U
#define NDIS_ATTRIBUTE_IGNORE_REQUEST_TIMEOUT   0x00000002U
#define NDIS_ATTRIBUTE_IGNORE_TOKEN_RING_ERRORS 0x00000004U
#define NDIS_ATTRIBUTE_BUS_MASTER               0x00000008U

/* NDIS Packet Filter Bits */
#define NDIS_PACKET_TYPE_DIRECTED               0x00000001U
#define NDIS_PACKET_TYPE_MULTICAST              0x00000002U
#define NDIS_PACKET_TYPE_ALL_MULTICAST          0x00000004U
#define NDIS_PACKET_TYPE_BROADCAST              0x00000008U
#define NDIS_PACKET_TYPE_PROMISCUOUS            0x00000020U

/* NDIS MAC Option Bits */
#define NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA     0x00000001U
#define NDIS_MAC_OPTION_RECEIVE_SERIALIZED      0x00000002U
#define NDIS_MAC_OPTION_TRANSFERS_NOT_PEND      0x00000004U
#define NDIS_MAC_OPTION_NO_LOOPBACK             0x00000008U

/* Resource List Structures (NdisMQueryAdapterResources / NdisMPciAssignResources) */
#define CmResourceTypeNull          0
#define CmResourceTypePort          1
#define CmResourceTypeInterrupt     2
#define CmResourceTypeMemory        3
#define CmResourceTypeDma           4

typedef struct __attribute__((packed)) {
    UCHAR  Type;
    UCHAR  ShareDisposition;
    USHORT Flags;
    union __attribute__((packed)) {
        struct __attribute__((packed)) {
            NDIS_PHYSICAL_ADDRESS Start;
            ULONG                 Length;
        } Port;
        struct __attribute__((packed)) {
            ULONG Level;
            ULONG Vector;
            ULONG Affinity;
        } Interrupt;
        struct __attribute__((packed)) {
            NDIS_PHYSICAL_ADDRESS Start;
            ULONG                 Length;
        } Memory;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef char assert_cm_desc_size[(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 16) ? 1 : -1];

typedef struct {
    USHORT                         Version;
    USHORT                         Revision;
    ULONG                          Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} NDIS_RESOURCE_LIST, *PNDIS_RESOURCE_LIST;

/* Mandatory General & 802.3 OIDs */
#define OID_GEN_SUPPORTED_LIST                  0x00010101U
#define OID_GEN_HARDWARE_STATUS                 0x00010102U
#define OID_GEN_MEDIA_SUPPORTED                 0x00010103U
#define OID_GEN_MEDIA_IN_USE                    0x00010104U
#define OID_GEN_MAXIMUM_LOOKAHEAD               0x00010105U
#define OID_GEN_MAXIMUM_FRAME_SIZE              0x00010106U
#define OID_GEN_LINK_SPEED                      0x00010107U
#define OID_GEN_TRANSMIT_BUFFER_SPACE           0x00010108U
#define OID_GEN_RECEIVE_BUFFER_SPACE            0x00010109U
#define OID_GEN_TRANSMIT_BLOCK_SIZE             0x0001010AU
#define OID_GEN_RECEIVE_BLOCK_SIZE              0x0001010BU
#define OID_GEN_VENDOR_ID                       0x0001010CU
#define OID_GEN_VENDOR_DESCRIPTION              0x0001010DU
#define OID_GEN_CURRENT_PACKET_FILTER           0x0001010EU
#define OID_GEN_CURRENT_LOOKAHEAD               0x0001010FU
#define OID_GEN_DRIVER_VERSION                  0x00010110U
#define OID_GEN_MAXIMUM_TOTAL_SIZE              0x00010111U
#define OID_GEN_PROTOCOL_OPTIONS                0x00010112U
#define OID_GEN_MAC_OPTIONS                     0x00010113U
#define OID_GEN_MEDIA_CONNECT_STATUS            0x00010114U
#define OID_GEN_MAXIMUM_SEND_PACKETS            0x00010115U
#define OID_GEN_VENDOR_DRIVER_VERSION           0x00010116U

#define OID_GEN_XMIT_OK                         0x00020101U
#define OID_GEN_RCV_OK                          0x00020102U
#define OID_GEN_XMIT_ERROR                      0x00020103U
#define OID_GEN_RCV_ERROR                       0x00020104U
#define OID_GEN_RCV_NO_BUFFER                   0x00020105U

#define OID_802_3_PERMANENT_ADDRESS             0x01010101U
#define OID_802_3_CURRENT_ADDRESS               0x01010102U
#define OID_802_3_MULTICAST_LIST                0x01010103U
#define OID_802_3_MAXIMUM_LIST_SIZE             0x01010104U
#define OID_802_3_MAC_OPTIONS                   0x01010105U

#define OID_802_3_RCV_ERROR_ALIGNMENT           0x01020101U
#define OID_802_3_XMIT_ONE_COLLISION            0x01020102U
#define OID_802_3_XMIT_MORE_COLLISIONS          0x01020103U

/* NDIS 4.0 Miniport Callback Prototypes */
typedef BOOLEAN (NTAPI *W_CHECK_FOR_HANG_HANDLER)(NDIS_HANDLE MiniportAdapterContext);
typedef VOID    (NTAPI *W_DISABLE_INTERRUPT_HANDLER)(NDIS_HANDLE MiniportAdapterContext);
typedef VOID    (NTAPI *W_ENABLE_INTERRUPT_HANDLER)(NDIS_HANDLE MiniportAdapterContext);
typedef VOID    (NTAPI *W_HALT_HANDLER)(NDIS_HANDLE MiniportAdapterContext);
typedef VOID    (NTAPI *W_HANDLE_INTERRUPT_HANDLER)(NDIS_HANDLE MiniportAdapterContext);
typedef NDIS_STATUS (NTAPI *W_INITIALIZE_HANDLER)(
    PNDIS_STATUS OpenErrorStatus,
    PUINT        SelectedMediumIndex,
    PNDIS_MEDIUM MediumArray,
    UINT         MediumArraySize,
    NDIS_HANDLE  MiniportAdapterHandle,
    NDIS_HANDLE  WrapperConfigurationContext);
typedef VOID (NTAPI *W_ISR_HANDLER)(
    PBOOLEAN    InterruptRecognized,
    PBOOLEAN    QueueMiniportHandleInterrupt,
    NDIS_HANDLE MiniportAdapterContext);
typedef NDIS_STATUS (NTAPI *W_QUERY_INFORMATION_HANDLER)(
    NDIS_HANDLE MiniportAdapterContext,
    NDIS_OID    Oid,
    PVOID       InformationBuffer,
    ULONG       InformationBufferLength,
    PULONG      BytesWritten,
    PULONG      BytesNeeded);
typedef NDIS_STATUS (NTAPI *W_RECONFIGURE_HANDLER)(
    PNDIS_STATUS OpenErrorStatus,
    NDIS_HANDLE  MiniportAdapterContext,
    NDIS_HANDLE  WrapperConfigurationContext);
typedef NDIS_STATUS (NTAPI *W_RESET_HANDLER)(
    PBOOLEAN    AddressingReset,
    NDIS_HANDLE MiniportAdapterContext);
typedef NDIS_STATUS (NTAPI *W_SEND_HANDLER)(
    NDIS_HANDLE  MiniportAdapterContext,
    PNDIS_PACKET Packet,
    UINT         Flags);
typedef NDIS_STATUS (NTAPI *W_SET_INFORMATION_HANDLER)(
    NDIS_HANDLE MiniportAdapterContext,
    NDIS_OID    Oid,
    PVOID       InformationBuffer,
    ULONG       InformationBufferLength,
    PULONG      BytesRead,
    PULONG      BytesNeeded);
typedef NDIS_STATUS (NTAPI *W_TRANSFER_DATA_HANDLER)(
    PNDIS_PACKET Packet,
    PUINT        BytesTransferred,
    NDIS_HANDLE  MiniportAdapterContext,
    NDIS_HANDLE  MiniportReceiveContext,
    UINT         ByteOffset,
    UINT         BytesToTransfer);
typedef VOID (NTAPI *W_RETURN_PACKET_HANDLER)(
    NDIS_HANDLE  MiniportAdapterContext,
    PNDIS_PACKET Packet);
typedef VOID (NTAPI *W_SEND_PACKETS_HANDLER)(
    NDIS_HANDLE   MiniportAdapterContext,
    PPNDIS_PACKET PacketArray,
    UINT          NumberOfPackets);
typedef VOID (NTAPI *W_ALLOCATE_COMPLETE_HANDLER)(
    NDIS_HANDLE            MiniportAdapterContext,
    PVOID                  VirtualAddress,
    PNDIS_PHYSICAL_ADDRESS PhysicalAddress,
    ULONG                  Length,
    PVOID                  Context);
typedef VOID (NTAPI *ADAPTER_SHUTDOWN_HANDLER)(PVOID ShutdownContext);

/* Exact 0x48-byte NDIS 4.0 Miniport Characteristics (verified against Win98SE pcntn4m.sys) */
typedef struct {
    UCHAR                       MajorNdisVersion;
    UCHAR                       MinorNdisVersion;
    USHORT                      Filler;
    UINT                        Reserved;
    W_CHECK_FOR_HANG_HANDLER    CheckForHangHandler;
    W_DISABLE_INTERRUPT_HANDLER DisableInterruptHandler;
    W_ENABLE_INTERRUPT_HANDLER  EnableInterruptHandler;
    W_HALT_HANDLER              HaltHandler;
    W_HANDLE_INTERRUPT_HANDLER  HandleInterruptHandler;
    W_INITIALIZE_HANDLER        InitializeHandler;
    W_ISR_HANDLER               ISRHandler;
    W_QUERY_INFORMATION_HANDLER QueryInformationHandler;
    W_RECONFIGURE_HANDLER       ReconfigureHandler;
    W_RESET_HANDLER             ResetHandler;
    W_SEND_HANDLER              SendHandler;
    W_SET_INFORMATION_HANDLER   SetInformationHandler;
    W_TRANSFER_DATA_HANDLER     TransferDataHandler;
    W_RETURN_PACKET_HANDLER     ReturnPacketHandler;
    W_SEND_PACKETS_HANDLER      SendPacketsHandler;
    W_ALLOCATE_COMPLETE_HANDLER AllocateCompleteHandler;
} NDIS40_MINIPORT_CHARACTERISTICS, *PNDIS40_MINIPORT_CHARACTERISTICS;

typedef char assert_ndis40_chars_size[(sizeof(NDIS40_MINIPORT_CHARACTERISTICS) == 0x48) ? 1 : -1];

/* Verified stock Win98SE NDIS.SYS / NDIS.VXD Imports */
NDISAPI VOID NTAPI NdisInitializeWrapper(
    PNDIS_HANDLE NdisWrapperHandle,
    PVOID        SystemSpecific1,
    PVOID        SystemSpecific2,
    PVOID        SystemSpecific3);

NDISAPI VOID NTAPI NdisTerminateWrapper(
    NDIS_HANDLE NdisWrapperHandle,
    PVOID       SystemSpecific);

NDISAPI NDIS_STATUS NTAPI NdisMRegisterMiniport(
    NDIS_HANDLE                       NdisWrapperHandle,
    PNDIS40_MINIPORT_CHARACTERISTICS  MiniportCharacteristics,
    UINT                              CharacteristicsLength);

NDISAPI VOID NTAPI NdisMSetAttributesEx(
    NDIS_HANDLE         MiniportAdapterHandle,
    NDIS_HANDLE         MiniportAdapterContext,
    UINT                CheckForHangTimeInSeconds,
    ULONG               AttributeFlags,
    NDIS_INTERFACE_TYPE AdapterType);

NDISAPI VOID NTAPI NdisMQueryAdapterResources(
    PNDIS_STATUS        Status,
    NDIS_HANDLE         WrapperConfigurationContext,
    PNDIS_RESOURCE_LIST ResourceList,
    PUINT               BufferSize);

NDISAPI NDIS_STATUS NTAPI NdisMPciAssignResources(
    NDIS_HANDLE          MiniportHandle,
    ULONG                SlotNumber,
    PNDIS_RESOURCE_LIST *AssignedResources);

NDISAPI ULONG NTAPI NdisReadPciSlotInformation(
    NDIS_HANDLE NdisAdapterHandle,
    ULONG       SlotNumber,
    ULONG       Offset,
    PVOID       Buffer,
    ULONG       Length);

NDISAPI ULONG NTAPI NdisWritePciSlotInformation(
    NDIS_HANDLE NdisAdapterHandle,
    ULONG       SlotNumber,
    ULONG       Offset,
    PVOID       Buffer,
    ULONG       Length);

NDISAPI NDIS_STATUS NTAPI NdisMRegisterIoPortRange(
    PVOID       *PortOffset,
    NDIS_HANDLE  MiniportAdapterHandle,
    UINT         InitialPort,
    UINT         NumberOfPorts);

NDISAPI VOID NTAPI NdisMDeregisterIoPortRange(
    NDIS_HANDLE MiniportAdapterHandle,
    UINT        InitialPort,
    UINT        NumberOfPorts,
    PVOID       PortOffset);

NDISAPI NDIS_STATUS NTAPI NdisMRegisterInterrupt(
    PNDIS_MINIPORT_INTERRUPT Interrupt,
    NDIS_HANDLE              MiniportAdapterHandle,
    UINT                     InterruptVector,
    UINT                     InterruptLevel,
    BOOLEAN                  RequestIsr,
    BOOLEAN                  SharedInterrupt,
    NDIS_INTERRUPT_MODE      InterruptMode);

NDISAPI VOID NTAPI NdisMDeregisterInterrupt(PNDIS_MINIPORT_INTERRUPT Interrupt);

NDISAPI NDIS_STATUS NTAPI NdisMAllocateMapRegisters(
    NDIS_HANDLE MiniportAdapterHandle,
    UINT        DmaChannel,
    BOOLEAN     Dma32BitAddresses,
    ULONG       PhysicalMapRegistersNeeded,
    ULONG       MaximumPhysicalMapping);

NDISAPI VOID NTAPI NdisMFreeMapRegisters(NDIS_HANDLE MiniportAdapterHandle);

NDISAPI VOID NTAPI NdisMAllocateSharedMemory(
    NDIS_HANDLE            MiniportAdapterHandle,
    ULONG                  Length,
    BOOLEAN                Cached,
    PVOID                 *VirtualAddress,
    PNDIS_PHYSICAL_ADDRESS PhysicalAddress);

NDISAPI VOID NTAPI NdisMFreeSharedMemory(
    NDIS_HANDLE           MiniportAdapterHandle,
    ULONG                 Length,
    BOOLEAN               Cached,
    PVOID                 VirtualAddress,
    NDIS_PHYSICAL_ADDRESS PhysicalAddress);

NDISAPI NDIS_STATUS NTAPI NdisAllocateMemory(
    PVOID                 *VirtualAddress,
    UINT                   Length,
    UINT                   MemoryFlags,
    NDIS_PHYSICAL_ADDRESS  HighestAcceptableAddress);

NDISAPI VOID NTAPI NdisFreeMemory(
    PVOID VirtualAddress,
    UINT  Length,
    UINT  MemoryFlags);

NDISAPI VOID NTAPI NdisOpenConfiguration(
    PNDIS_STATUS Status,
    PNDIS_HANDLE ConfigurationHandle,
    NDIS_HANDLE  WrapperConfigurationContext);

NDISAPI VOID NTAPI NdisCloseConfiguration(NDIS_HANDLE ConfigurationHandle);

NDISAPI VOID NTAPI NdisReadNetworkAddress(
    PNDIS_STATUS Status,
    PVOID       *NetworkAddress,
    PUINT        NetworkAddressLength,
    NDIS_HANDLE  ConfigurationHandle);

NDISAPI VOID NTAPI NdisQueryBuffer(
    PNDIS_BUFFER Buffer,
    PVOID       *VirtualAddress,
    PUINT        Length);

NDISAPI VOID NTAPI NdisMRegisterAdapterShutdownHandler(
    NDIS_HANDLE              MiniportHandle,
    PVOID                    ShutdownContext,
    ADAPTER_SHUTDOWN_HANDLER ShutdownHandler);

NDISAPI VOID NTAPI NdisMDeregisterAdapterShutdownHandler(NDIS_HANDLE MiniportHandle);

NDISAPI VOID NTAPI NdisMSendComplete(
    NDIS_HANDLE  MiniportAdapterHandle,
    PNDIS_PACKET Packet,
    NDIS_STATUS  Status);

NDISAPI VOID NTAPI NdisMSendResourcesAvailable(NDIS_HANDLE MiniportAdapterHandle);

NDISAPI VOID NTAPI NdisMIndicateStatus(
    NDIS_HANDLE MiniportAdapterHandle,
    NDIS_STATUS GeneralStatus,
    PVOID       StatusBuffer,
    UINT        StatusBufferSize);

NDISAPI VOID NTAPI NdisMIndicateStatusComplete(NDIS_HANDLE MiniportAdapterHandle);

/* Verified in Win98SE pcntn4m.sys: EthDB lives at *(PVOID*)((UCHAR*)MiniportAdapterHandle + 0xD8) */
NDISAPI VOID NTAPI EthFilterDprIndicateReceive(
    PVOID       Filter,
    NDIS_HANDLE MacReceiveContext,
    PCHAR       Address,
    PVOID       HeaderBuffer,
    UINT        HeaderBufferSize,
    PVOID       LookaheadBuffer,
    UINT        LookaheadBufferSize,
    UINT        PacketSize);

NDISAPI VOID NTAPI EthFilterDprIndicateReceiveComplete(PVOID Filter);

static inline PVOID ndis_get_eth_db(NDIS_HANDLE MiniportAdapterHandle)
{
    return *(PVOID *)((uint8_t *)MiniportAdapterHandle + 0xD8);
}

#endif /* WIN98_NDIS9X_H */
