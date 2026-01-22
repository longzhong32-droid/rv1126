/******************************************************************************
Copyright (C) 2021-2023 广州敏视数码科技有限公司版权所有.

文件名：mpp_vdec.c

作者: lyn    版本: v1.0.0(初始版本号)   日期: 2021-12-22

文件功能描述: 定义vdec功能

其他: // 其他内容说明

版本: v1.0.0(最新版本号)

函数列表: // 主要函数列表,每条记录应包括函数名及功能简要说明

历史记录: // 修改历史记录列表,每条记录应包括修改日期,作者及修改内容简述

说明：封装RK 解码模块信息 bug: 拷贝的话使用RGA拷贝到外部接口的buf上，造成耗时；

*******************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <error.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/prctl.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>

#include "sharefifo.h"
#include "print.h"
#include "common.h"
#include "rkmedia_api.h"
#include "mpp_com.h"
#include "mpp_sys.h"
#include "mpp_vdec.h"
#include "media.h"

#include "libdrm/xf86drm.h"
#include "libdrm/xf86drmMode.h"
#include "libdrm/drm/drm_fourcc.h"
#include "libdrm/drm/drm_mode.h"
#include "drmrga.h"

#include "rga.h"
#include "RgaApi.h"
#include "im2d.h"

/* DRM buffer 状态 */
typedef enum tagVdecDrmBufStatus_E
{
    VDEC_BUF_FORBID = 0x00,        /* BUF不可读不可写 */
    VDEC_BUF_WRITE,                /* BUF只写 */
    VDEC_BUF_RW,                   /* BUF可读写 */
    VDEC_BUF_READ,                 /* BUF只读 */

    VDEC_BUF_BUTT
} VDEC_DRM_BUF_STA_E;

/* 解码数据存放DMAbuffer信息 */
typedef struct tagVdecDrmBufInfo_S
{
    sint32  s32Fd;                  /* DMA-BUF 对应的文件描述符 */
    sint32  s32Handle;              /* DMA-BUF 对应的句柄 */
    void    *virAddr;               /* DMA-BUF 对应的虚拟内存地址 */
    void    *phyAddr;               /* DMA-BUF 对应的物理地址 */
    uint32  u32Size;                /* BUF对应的大小 */
    uint32  u32Width;               /* BUF对应的宽度 */
    uint32  u32Height;              /* BUF对应的高度 */
    uint32  u32HorStride;           /* BUF对应的虚宽，16字节对齐 */
    uint32  u32VerStride;           /* BUF对应的虚高，16字节对齐 */
    uint32  u32Format;              /* BUF对应的格式 */
    VDEC_DRM_BUF_STA_E enBufStatus; /* BUF状态 */
} VDEC_DRM_BUF_INFO_S;

/* 堆空间Buffer状态 */
typedef enum tagVdecHeapBufStatus_E
{
    VDEC_HEAP_BUF_FORBID = 0x00,        /* BUF不可读不可写 */
    VDEC_HEAP_BUF_WRITE,                /* BUF只写 */
    VDEC_HEAP_BUF_RW,                   /* BUF可读写 */
    VDEC_HEAP_BUF_READ,                 /* BUF只读 */

    VDEC_HEAP_BUF_BUTT

} VDEC_HEAP_BUF_STA_E;


/* 数据堆信息 */
typedef struct tgaVdecHeapBufInfo_S
{
    uint32      u32Width;           /* BUF对应的宽度 */
    uint32      u32Height;          /* BUF对应的高度 */
    uint32      u32Size;            /* 缓存空间大小 */
    void        *virAddr;           /* 缓存空间地址 */
    VDEC_HEAP_BUF_STA_E    enBufStatus;/* 缓存状态 */
} VDEC_HEAP_BUF_INFO_S;

/* 视频解码模块控制信息 */
typedef struct tagVdecInfo_S
{
    uint32                  u32ChnNum;                      /* 解码通道数数目 */
    uint32                  u32Width;                       /* 图像宽 */
    uint32                  u32Height;                      /* 图像高 */
    sint32                  s32DevFd;                       /* 显卡设备文件描述符 */
    sint32                  s32WriteBufIdx;                 /* 轮换写buffer索引 */
    sint32                  s32ReadBufIdx;                  /* 轮换读buffer索引 */
    sint32                  s32QueId;                       /* 队列号 */
    struct rgaContext       *stRgaCtx;                      /* RGA配置信息 */
    MPP_VDEC_CHN_CFG_S      astVdecChn[VIDEO_VDEC_CHN_MAX]; /* 解码通道 */
    VDEC_DRM_BUF_INFO_S     astDrmBuf[VDEC_DRM_BUF_NUM];    /* 申请的DRM_BUF内存块 */
    VDEC_HEAP_BUF_INFO_S    astHeapBuf[VDEC_HEAP_BUF_NUM];  /* 申请堆 */
    pthread_t               pMainTid;                       /* 主监控线程ID */
    SV_BOOL                 bRunning;                       /* 线程是否正在运行 */
    pthread_mutex_t         mutexLock;                      /* 通道操作线程互斥锁 */
} MPP_VDEC_INFO_S;

MPP_VDEC_INFO_S m_stVdecInfo = {0};     /* 视频解码控制信息 */

static long long int microtime()
{
  struct timeval time;
  gettimeofday(&time, NULL); //This actually returns a struct that has microsecond precision.
  long long int microsec = ((long long)time.tv_sec * 1000000) + time.tv_usec;
  return microsec;
}

/******************************************************************************
 * 函数功能: 数据所占位数转换
 * 输入参数: format -- 视频格式数据
 * 输出参数: 无
 * 返回值  : 位数
 * 注意    : 无
 *****************************************************************************/
static inline sint32 format_to_bpp(sint32 format)
{
    switch (format) {
    case DRM_FORMAT_NV12:
    case DRM_FORMAT_NV12_10:
    case DRM_FORMAT_YUV420:
        return 8;
    case DRM_FORMAT_BGR565:
    case DRM_FORMAT_RGB565:
        return 16;
    case DRM_FORMAT_BGR888:
    case DRM_FORMAT_RGB888:
        return 24;
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_RGBA8888:
    default:
        return 32;
    }
}

/******************************************************************************
 * 函数功能: 数据所占字节数
 * 输入参数: format -- 视频格式数据
 * 输出参数: 无
 * 返回值  : 位数
 * 注意    : 无
 *****************************************************************************/
static float format_to_bytes(sint32 format)
{
    switch (format) {
    case DRM_FORMAT_NV12:
    case DRM_FORMAT_NV12_10:
    case DRM_FORMAT_YUV420:
        return 1.5;
    case DRM_FORMAT_BGR565:
    case DRM_FORMAT_RGB565:
    case DRM_FORMAT_UYVY:
        return 2;
    case DRM_FORMAT_BGR888:
    case DRM_FORMAT_RGB888:
        return 3;
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_RGBA8888:
    default:
        return 4;
    }

}

/******************************************************************************
 * 函数功能: 释放堆空间
 * 输入参数: pstHeapBuf -- buffer信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 vdec_heap_destroy(VDEC_HEAP_BUF_INFO_S *pstHeapBuf)
{
    if(NULL == pstHeapBuf)
    {
        return ERR_NULL_PTR;
    }
    free(pstHeapBuf->virAddr);
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建用户堆空间
 * 输入参数: u32Width -- 宽 u32Height -- 高
             pstHeapBuf -- buffer信息 u32Format -- 数据格式
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 vdec_heap_create(VDEC_HEAP_BUF_INFO_S *pstHeapBuf, uint32 u32Width, uint32 u32Height, uint32 u32Format)
{
    uint32 u32Size = 0, i = 0;
    float f32Bytes = format_to_bytes(u32Format);
    void * pHeapBuf = NULL;
    if (NULL == pstHeapBuf)
    {
        return ERR_NULL_PTR;
    }

    u32Size = u32Width * u32Height * f32Bytes;

    pHeapBuf = malloc(u32Size);
    if (NULL == pHeapBuf)
    {
        print_level(SV_ERROR, "malloc fialed \n");
        return SV_FAILURE;
    }
    pstHeapBuf->virAddr = pHeapBuf;
    pstHeapBuf->u32Size = u32Size;
    pstHeapBuf->u32Width = u32Width;
    pstHeapBuf->u32Height = u32Height;

    //print_level(SV_DEBUG, "heap W:%u H:%u size:%d\n",pstHeapBuf->u32Width, pstHeapBuf->u32Height, pstHeapBuf->u32Size);

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁DRMbuffer
 * 输入参数: s32Fd -- 设备文件描述符
              pstDrmBuf -- buffer信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 vdec_drm_destroy_fb(sint32 s32Fd, VDEC_DRM_BUF_INFO_S *pstDrmBuf)
{
    if(pstDrmBuf->virAddr && pstDrmBuf->u32Size > 0)
    {
        munmap(pstDrmBuf->virAddr, pstDrmBuf->u32Size);
        pstDrmBuf->virAddr = NULL;
        pstDrmBuf->u32Size = 0;
    }

    if(pstDrmBuf->s32Handle)
    {
        struct drm_mode_destroy_dumb destroy = {0};
        destroy.handle = pstDrmBuf->s32Handle;
        drmIoctl(s32Fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
        pstDrmBuf->s32Handle = 0;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建DRMbuffer
 * 输入参数: s32Fd -- 设备文件描述符 u32Width -- 宽 u32Height -- 高
             pstDrmBuf -- buffer信息 u32Format -- 数据格式
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 vdec_drm_create_fb(sint32 s32Fd, VDEC_DRM_BUF_INFO_S *pstDrmBuf, uint32 u32Width, uint32 u32Height, uint32 u32Format)
{
    sint32 s32Ret;
    struct drm_mode_create_dumb create = {0};
    struct drm_mode_map_dumb map = {0};
    void *viraddr;
    sint32 s32DrmFd;

    create.width = u32Width;
    create.height = u32Height;
    create.bpp = format_to_bpp(u32Format);
    if(u32Format == DRM_FORMAT_NV12)
    {
        create.height = u32Height * 3 / 2;
    }

    pstDrmBuf->u32Width = u32Width;
    pstDrmBuf->u32Height = u32Height;
    pstDrmBuf->u32Format = u32Format;

    s32Ret = drmIoctl(s32Fd, DRM_IOCTL_MODE_CREATE_DUMB, &create);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmIoctl DRM_IOCTL_MODE_CREATE_DUMB failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    pstDrmBuf->s32Handle = create.handle;
    map.handle = create.handle;
    s32Ret = drmIoctl(s32Fd, DRM_IOCTL_MODE_MAP_DUMB, &map);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmIoctl DRM_IOCTL_MODE_MAP_DUMB fail! [err=%d]\n", s32Ret);
        vdec_drm_destroy_fb(s32Fd, pstDrmBuf);
        return SV_FAILURE;
    }

    viraddr = mmap(0, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,  s32Fd, map.offset);
    if(NULL == viraddr)
    {
        print_level(SV_ERROR, "mmap failed\n [err=%d]\n", s32Ret);
        vdec_drm_destroy_fb(s32Fd, pstDrmBuf);
        return SV_FAILURE;
    }
    pstDrmBuf->virAddr   = viraddr;
    pstDrmBuf->u32Size   = create.size;

    s32Ret = drmPrimeHandleToFD(s32Fd, create.handle, 0, &s32DrmFd);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmIoctl DRM_IOCTL_MODE_MAP_DUMB fail! [err=%d]\n", s32Ret);
        vdec_drm_destroy_fb(s32Fd, pstDrmBuf);
        return SV_FAILURE;
    }
    pstDrmBuf->s32Fd = s32DrmFd;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建H264解码通道
 * 输入参数: s32Chn -- 通道
             pstDecodeH264 -- H264编解码信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_H264ChnCreate(sint32 s32Chn, VIDEO_DECODE_H264_S *pstDecodeH264)
{
    sint32 s32Ret = -1;
    VDEC_CHN_ATTR_S stVdecAttr = {0};
    MPP_VDEC_CHN_CFG_S stVdecChnCfg = {0};
    if(NULL == pstDecodeH264)
    {
        return ERR_NULL_PTR;
    }

    if(s32Chn > VIDEO_VDEC_CHN_MAX)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if(SV_TRUE == m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bCreated)
    {
        return ERR_EXIST;
    }

    stVdecAttr.enCodecType = RK_CODEC_TYPE_H264;
    stVdecAttr.enDecodecMode = ((pstDecodeH264->enDecodeMode == VDEC_DECODE_HARDWARE) ? VIDEO_DECODEC_HADRWARE:VIDEO_DECODEC_SOFTWARE);
    stVdecAttr.enMode = ((pstDecodeH264->enDataMode == VDEC_MODE_FRAME) ?VIDEO_MODE_FRAME : VIDEO_MODE_STREAM);

    s32Ret = RK_MPI_VDEC_CreateChn(s32Chn, &stVdecAttr);
    if(s32Ret)
    {
        print_level(SV_ERROR, "Create Vdec[%d] failed! ret=%d\n",s32Chn, s32Ret);
        return s32Ret;
    }

    stVdecChnCfg.s32VdecFd = RK_MPI_VDEC_GetFd(s32Chn);
    if(stVdecChnCfg.s32VdecFd <= 0)
    {
        print_level(SV_DEBUG, "get vdec chn fd failed\n");
        return SV_FAILURE;
    }

    stVdecChnCfg.bCreated = SV_TRUE;
    stVdecChnCfg.bVaild = SV_TRUE;
    stVdecChnCfg.bEnable = SV_FALSE;
    stVdecChnCfg.s32VdecChnId = s32Chn;
    stVdecChnCfg.enDataMode = pstDecodeH264->enDataMode;
    stVdecChnCfg.enDecodeMode = pstDecodeH264->enDecodeMode;
    stVdecChnCfg.enCodeType = VDEC_CODEC_TYPE_H264;
    stVdecChnCfg.enChnIndex = VDEC_CHN_H264;
    stVdecChnCfg.u32Height = pstDecodeH264->u32PicHeight;
    stVdecChnCfg.u32Width = pstDecodeH264->u32PicWidth;

    m_stVdecInfo.astVdecChn[VDEC_CHN_H264] = stVdecChnCfg;
    ++m_stVdecInfo.u32ChnNum;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁H264解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_H264ChnDestroy(sint32 s32Chn)
{
    sint32 s32Ret = -1;
    if((s32Chn != m_stVdecInfo.astVdecChn[VDEC_CHN_H264].s32VdecChnId)
        && (SV_TRUE == m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bCreated))
    {
        return ERR_INVALID_CHNID;
    }

    memset(&(m_stVdecInfo.astVdecChn[VDEC_CHN_H264]), 0, sizeof(MPP_VDEC_CHN_CFG_S));

    s32Ret = RK_MPI_VDEC_DestroyChn(s32Chn);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "Destory Vdec[%d] failed! ret=%d\n", s32Chn, s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 使能H264解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_H264ChnEnable(sint32 s32Chn)
{
    if((s32Chn != m_stVdecInfo.astVdecChn[VDEC_CHN_H264].s32VdecChnId)
        && (SV_TRUE == m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bCreated))
    {
        return ERR_INVALID_CHNID;
    }

    m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bEnable = SV_TRUE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 关闭H264解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_H264ChnDisable(sint32 s32Chn)
{
    if((s32Chn != m_stVdecInfo.astVdecChn[VDEC_CHN_H264].s32VdecChnId)
        && (SV_TRUE == m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bCreated))
    {
        return ERR_INVALID_CHNID;
    }

    m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bEnable = SV_FALSE;
    m_stVdecInfo.astVdecChn[VDEC_CHN_H264].bStart = SV_FALSE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 往H264通道发送待解码数据
 * 输入参数: s32Chn -- 通道 pstVdecFrame -- 解码数据信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_H264DataSend(sint32 s32Chn, VDEC_FRAME_S *pstVdecFrame, SV_BOOL bBlock)
{
    sint32 s32Ret = 0;
#if 1
    MEDIA_BUFFER mb =  RK_MPI_MB_CreateBuffer(pstVdecFrame->u32Len, RK_TRUE, 0);
    //RK_MPI_MB_BeginCPUAccess(mb, RK_FALSE);
    memcpy(RK_MPI_MB_GetPtr(mb), pstVdecFrame->pu8Addr, pstVdecFrame->u32Len);
    //RK_MPI_MB_EndCPUAccess(mb, RK_FALSE);
    RK_MPI_MB_SetSize(mb, pstVdecFrame->u32Len);
    RK_MPI_MB_SetTimestamp(mb, pstVdecFrame->u64PTS);
    s32Ret = RK_MPI_SYS_SendMediaBuffer(RK_ID_VDEC, 0, mb);
    if(0 != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_SYS_SendMediaBuffer failed! ret=%d\n", s32Ret);
        return s32Ret;
    }
    RK_MPI_MB_ReleaseBuffer(mb);
#else
    static MEDIA_BUFFER mb = NULL;
    if (!mb)
    {
        mb =  RK_MPI_MB_CreateBuffer(1920 * 1080 * 2, RK_TRUE, 0);
    }
    memcpy(RK_MPI_MB_GetPtr(mb), pstVdecFrame->pu8Addr, pstVdecFrame->u32Len);
    RK_MPI_MB_SetSize(mb, pstVdecFrame->u32Len);
    RK_MPI_SYS_SendMediaBuffer(RK_ID_VDEC, 0, mb);
    sleep_ms(5);
    //RK_MPI_MB_ReleaseBuffer(mb);
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建解码通道
 * 输入参数: s32Chn -- 通道
              pstVdecCfg -- 解码配置信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_ChnCreate(sint32 s32Chn, MPP_VDEC_CONF_S *pstVdecCfg)
{
    sint32 s32Ret = -1, i;
    VDEC_CHN_ATTR_S stVdecAttr = {0};
    MPP_VDEC_CHN_CFG_S stVdecChnCfg = {0};
    if(NULL == pstVdecCfg)
    {
        return ERR_NULL_PTR;
    }

    if(s32Chn > VIDEO_VDEC_CHN_MAX)
    {
        return ERR_ILLEGAL_PARAM;
    }

    /* 检测通道是否已创建*/
    for(i=0; i<VIDEO_VDEC_CHN_MAX; i++)
    {
        if((s32Chn == m_stVdecInfo.astVdecChn[i].s32VdecChnId)
            && (SV_TRUE == m_stVdecInfo.astVdecChn[i].bCreated))
        {
            return ERR_EXIST;
        }
    }

    /* 解码数据源类型 */
    switch(pstVdecCfg->enVdecType)
    {
        case VDEC_CODEC_TYPE_H264:
            stVdecAttr.enCodecType = RK_CODEC_TYPE_H264;
            stVdecChnCfg.enChnIndex = VDEC_CHN_H264;
            break;
        case VDEC_CODEC_TYPE_H265:
            stVdecAttr.enCodecType = RK_CODEC_TYPE_H265;
            stVdecChnCfg.enChnIndex = VDEC_CHN_H265;
            break;
        case VDEC_CODEC_TYPE_JPEG:
            stVdecAttr.enCodecType = RK_CODEC_TYPE_JPEG;
            stVdecChnCfg.enChnIndex = VDEC_CHN_JPEG;
            break;
        case VDEC_CODEC_TYPE_MJPEG:
        default:
            print_level(SV_ERROR, "unknow decode data type\n");
            return ERR_ILLEGAL_PARAM;
    }
    /* 解码方式 */
    switch(pstVdecCfg->enDecodeMode)
    {
        case VDEC_DECODE_HARDWARE:
            stVdecAttr.enDecodecMode = VIDEO_DECODEC_HADRWARE;
            break;
        case VDEC_DECODE_SOFTWARE:
            stVdecAttr.enDecodecMode = VIDEO_DECODEC_SOFTWARE;
            break;
        default:
            print_level(SV_ERROR, "unknow type for decoing\n");
            return ERR_ILLEGAL_PARAM;
    }
    /* 数据源输入方式 */
    switch(pstVdecCfg->enDataMode)
    {
        case VDEC_MODE_FRAME:
            stVdecAttr.enMode = VIDEO_MODE_FRAME;
            break;
        case VDEC_MODE_STREAM:
            stVdecAttr.enMode = VIDEO_MODE_STREAM;
            break;
        case VDEC_MODE_COMPAT:
        default:
            print_level(SV_ERROR, "unknow ");
            return ERR_ILLEGAL_PARAM;
    }

    s32Ret = RK_MPI_VDEC_CreateChn(s32Chn, &stVdecAttr);
    if(s32Ret)
    {
        print_level(SV_ERROR, "Create Vdec[%d] failed! ret=%d\n",s32Chn, s32Ret);
        return s32Ret;
    }

    stVdecChnCfg.s32VdecFd = RK_MPI_VDEC_GetFd(s32Chn);
    if(stVdecChnCfg.s32VdecFd <= 0)
    {
        print_level(SV_DEBUG, "get vdec chn fd failed\n");
        return SV_FAILURE;
    }

    stVdecChnCfg.bCreated = SV_TRUE;
    stVdecChnCfg.bVaild = SV_TRUE;
    stVdecChnCfg.bEnable = SV_FALSE;
    stVdecChnCfg.s32VdecChnId = s32Chn;
    stVdecChnCfg.enDataMode = pstVdecCfg->enDataMode;
    stVdecChnCfg.enDecodeMode = pstVdecCfg->enDecodeMode;
    stVdecChnCfg.enCodeType = pstVdecCfg->enVdecType;
    stVdecChnCfg.u32Height = pstVdecCfg->u32Height;
    stVdecChnCfg.u32Width = pstVdecCfg->u32Width;

    m_stVdecInfo.astVdecChn[stVdecChnCfg.enChnIndex] = stVdecChnCfg;
    ++m_stVdecInfo.u32ChnNum;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_ChnDestroy(sint32 s32Chn)
{
    sint32 s32Ret = -1 , i = 0;
    SV_BOOL bIsExist = SV_FALSE;
    /* 检测通道是否已创建*/
    for(i=0; i<VIDEO_VDEC_CHN_MAX; i++)
    {
        if((s32Chn == m_stVdecInfo.astVdecChn[i].s32VdecChnId)
            && (SV_TRUE == m_stVdecInfo.astVdecChn[i].bCreated))
        {
            bIsExist = SV_TRUE;
            break;
        }
    }

    if(SV_FALSE == bIsExist)
    {
        return ERR_ILLEGAL_PARAM;
    }

    s32Ret = RK_MPI_VDEC_DestroyChn(s32Chn);
    if(s32Ret)
    {
        print_level(SV_ERROR, "Destory Vdec[%d] failed! ret=%d\n", s32Chn, s32Ret);
        return s32Ret;
    }

    memset(&(m_stVdecInfo.astVdecChn[i]), 0, sizeof(MPP_VDEC_CHN_CFG_S));
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 使能解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_ChnEnable(sint32 s32Chn)
{
    sint32 i = 0;
    SV_BOOL bIsExist = SV_FALSE;

    for(i=0; i<VIDEO_VDEC_CHN_MAX; i++)
    {
        if((s32Chn == m_stVdecInfo.astVdecChn[i].s32VdecChnId)
            && (SV_TRUE == m_stVdecInfo.astVdecChn[i].bCreated))
        {
            bIsExist = SV_TRUE;
            break;
        }
    }

    if(SV_FALSE == bIsExist)
    {
        return ERR_ILLEGAL_PARAM;
    }

    m_stVdecInfo.astVdecChn[i].bEnable = SV_TRUE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 关闭解码通道
 * 输入参数: s32Chn -- 通道
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_ChnDisable(sint32 s32Chn)
{
    sint32 i = 0;
    SV_BOOL bIsExist = SV_FALSE;

    for(i=0; i<VIDEO_VDEC_CHN_MAX; i++)
    {
        if((s32Chn == m_stVdecInfo.astVdecChn[i].s32VdecChnId)
            && (SV_TRUE == m_stVdecInfo.astVdecChn[i].bCreated))
        {
            bIsExist = SV_TRUE;
            break;
        }
    }

    if(SV_FALSE == bIsExist)
    {
        return ERR_ILLEGAL_PARAM;
    }

    m_stVdecInfo.astVdecChn[i].bEnable = SV_FALSE;
    m_stVdecInfo.astVdecChn[i].bStart = SV_FALSE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 往通道发送待解码数据
 * 输入参数: s32Chn -- 通道 pu8Addr -- 数据地址 u32Size -- 数据长度
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_DataSend(sint32 s32Chn, uint8 *pu8Addr, uint32 u32Size)
{
    MEDIA_BUFFER mb =  RK_MPI_MB_CreateBuffer(u32Size, RK_TRUE, 0);
    memcpy(RK_MPI_MB_GetPtr(mb), pu8Addr, u32Size);
    RK_MPI_MB_SetSize(mb, u32Size);
    RK_MPI_SYS_SendMediaBuffer(RK_ID_VDEC, s32Chn, mb);
    RK_MPI_MB_ReleaseBuffer(mb);

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 获取VDEC通道数据
 * 输入参数: ppvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_GetFrame(void **ppvBuf)
{
    void *pbmp = NULL;
    static sint32 s32LastIndex = 0;
    sint32 i = 0;
    sint32 s32CurIndex = 0;

    if(ppvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    pthread_mutex_lock(&m_stVdecInfo.mutexLock);
    s32CurIndex = (m_stVdecInfo.s32ReadBufIdx+1) % VDEC_DRM_BUF_NUM;
    //print_level(SV_INFO, "read buf id: %d\n", s32CurIndex);

    if (VDEC_BUF_READ == m_stVdecInfo.astDrmBuf[s32CurIndex].enBufStatus)
    {
        s32LastIndex = s32CurIndex;
    }
    else
    {
        for (i = 0; i < 2; i++)
        {
            s32CurIndex = (m_stVdecInfo.s32ReadBufIdx+2+i) % VDEC_DRM_BUF_NUM;
            if (VDEC_BUF_READ == m_stVdecInfo.astDrmBuf[s32CurIndex].enBufStatus)
            {
                print_level(SV_WARN, "found buf[%d] is readable!\n", s32CurIndex);
                s32LastIndex = s32CurIndex;
                break;
            }
        }

        if (i >= 2)
        {
            print_level(SV_WARN, "all buf is not readable!\n");
            goto skip;
        }
    }
    pbmp = m_stVdecInfo.astDrmBuf[s32LastIndex].virAddr;
    *ppvBuf = pbmp;
    m_stVdecInfo.s32ReadBufIdx = s32LastIndex;
    pthread_mutex_unlock(&m_stVdecInfo.mutexLock);
    return SV_SUCCESS;
skip:
    pthread_mutex_unlock(&m_stVdecInfo.mutexLock);
    return SV_FAILURE;

}

/******************************************************************************
 * 函数功能: 释放VDEC通道数据
 * 输入参数: s32Chn --- 编码通道号 [0, MPP_VPSS_CHN_BUTT)
             ppvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_ReleaseFrame(void **ppvBuf)
{
    sint32 i = 0;
    void *pbmp = *ppvBuf;

    if(*ppvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    pthread_mutex_lock(&m_stVdecInfo.mutexLock);
    for(i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        if(m_stVdecInfo.astDrmBuf[i].virAddr == pbmp)
        {
            m_stVdecInfo.astDrmBuf[i].enBufStatus = VDEC_BUF_WRITE;
            m_stVdecInfo.astHeapBuf[i].enBufStatus = VDEC_HEAP_BUF_WRITE;
            break;
        }
    }

    if(i > VDEC_DRM_BUF_NUM)
    {
        print_level(SV_WARN, "Free Buffer fail!\n");
        return SV_FAILURE;
    }

    pthread_mutex_unlock(&m_stVdecInfo.mutexLock);

    *ppvBuf = NULL;
    return SV_SUCCESS;

}

/******************************************************************************
 * 函数功能: RGA拷贝
 * 输入参数: pstDrmBuf_dst -- 目的drmbuffer  pstDrmBuf_src -- 源drmbuffer
              pstRgn_dst -- 目的矩形框 pstRgn_src -- 源矩形框
 * 输出参数: 目的drmbuffer
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_copy(VDEC_DRM_BUF_INFO_S *pstDrmBuf_dst, VDEC_DRM_BUF_INFO_S *pstDrmBuf_src, SV_RECT_S *pstRgn_dst, SV_RECT_S *pstRgn_src)
{
    sint32 s32Ret;
    rga_info_t rga_dst = {0}, rga_src = {0};

    if(pstDrmBuf_dst == NULL || pstDrmBuf_src == NULL || pstRgn_dst == NULL || pstRgn_src == NULL || pstDrmBuf_dst->virAddr == NULL || NULL == pstDrmBuf_src->virAddr)
    {
        print_level(SV_ERROR, "address invalid!\n");
        return SV_ERROR;
    }

    rga_dst.rect.xoffset    = pstRgn_dst->s32X;
    rga_dst.rect.yoffset    = pstRgn_dst->s32Y;
    rga_dst.rect.width      = pstRgn_dst->u32Width;
    rga_dst.rect.height     = pstRgn_dst->u32Height;
    rga_dst.rect.wstride    = pstDrmBuf_dst->u32Width;
    rga_dst.rect.hstride    = pstDrmBuf_dst->u32Height;
    rga_dst.rect.format     = RK_FORMAT_YCbCr_420_SP;
    rga_dst.fd              = pstDrmBuf_dst->s32Fd;
    rga_dst.virAddr         = pstDrmBuf_dst->virAddr;
    rga_dst.format          = RK_FORMAT_YCbCr_420_SP;
    rga_dst.bufferSize      = pstDrmBuf_dst->u32Size;

    rga_src.rect.xoffset    = pstRgn_src->s32X;
    rga_src.rect.yoffset    = pstRgn_src->s32Y;
    rga_src.rect.width      = pstRgn_src->u32Width;
    rga_src.rect.height     = pstRgn_src->u32Height;
    rga_src.rect.wstride    = pstDrmBuf_src->u32HorStride;
    rga_src.rect.hstride    = pstDrmBuf_src->u32VerStride;
    rga_src.rect.format     = RK_FORMAT_YCbCr_420_SP;
    rga_src.fd              = pstDrmBuf_src->s32Fd;
    rga_src.virAddr         = pstDrmBuf_src->virAddr;
    rga_src.format          = RK_FORMAT_YCbCr_420_SP;
    rga_src.bufferSize      = pstDrmBuf_src->u32Size;

    #if 0
    printf("src X: %d y %d recw: %d rech: %d recws: %d recwh: %d format: %x fd: %d addr:%08x bufsize %d\n",\
                rga_src.rect.xoffset, rga_src.rect.yoffset, rga_src.rect.width, rga_src.rect.height, rga_src.rect.wstride, rga_src.rect.hstride,\
                rga_src.rect.format, rga_src.fd, rga_src.virAddr,rga_src.bufferSize);
    printf("dst X: %d y %d recw: %d rech: %d recws: %d recwh: %d format: %x fd: %d addr:%08x bufsize %d\n",\
                rga_dst.rect.xoffset, rga_dst.rect.yoffset, rga_dst.rect.width, rga_dst.rect.height, rga_dst.rect.wstride, rga_dst.rect.hstride,\
                rga_dst.rect.format, rga_dst.fd, rga_dst.virAddr,rga_dst.bufferSize);
    #endif

    s32Ret = RgaBlit(&rga_src, &rga_dst, NULL);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "RgaBlit fail! [err=%#x]\n", s32Ret);
        return SV_SUCCESS;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: RGA拷贝
 * 输入参数: pstDrmBuf_dst -- 目的drmbuffer  pstDrmBuf_src -- 源drmbuffer
              pstRgn_dst -- 目的矩形框 pstRgn_src -- 源矩形框
 * 输出参数: 目的drmbuffer
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_heapcopy(VDEC_HEAP_BUF_INFO_S *pstHeapBuf_dst, VDEC_DRM_BUF_INFO_S *pstDrmBuf_src, SV_RECT_S *pstRgn_dst, SV_RECT_S *pstRgn_src)
{
    sint32 s32Ret;
    rga_info_t rga_dst = {0}, rga_src = {0};

    if(pstHeapBuf_dst == NULL || pstDrmBuf_src == NULL || pstRgn_dst == NULL || pstRgn_src == NULL)
    {
        print_level(SV_ERROR, "address invalid!\n");
        return SV_ERROR;
    }

    rga_dst.rect.xoffset    = pstRgn_dst->s32X;
    rga_dst.rect.yoffset    = pstRgn_dst->s32Y;
    rga_dst.rect.width      = pstRgn_dst->u32Width;
    rga_dst.rect.height     = pstRgn_dst->u32Height;
    rga_dst.rect.wstride    = pstHeapBuf_dst->u32Width;
    rga_dst.rect.hstride    = pstHeapBuf_dst->u32Height;
    rga_dst.rect.format     = RK_FORMAT_YCbCr_420_SP;
    rga_dst.virAddr         = pstHeapBuf_dst->virAddr;
    rga_dst.format          = RK_FORMAT_YCbCr_420_SP;
    rga_dst.bufferSize      = pstHeapBuf_dst->u32Size;

    rga_src.rect.xoffset    = pstRgn_src->s32X;
    rga_src.rect.yoffset    = pstRgn_src->s32Y;
    rga_src.rect.width      = pstRgn_src->u32Width;
    rga_src.rect.height     = pstRgn_src->u32Height;
    rga_src.rect.wstride    = pstDrmBuf_src->u32Width;
    rga_src.rect.hstride    = pstDrmBuf_src->u32Height;
    rga_src.rect.format     = RK_FORMAT_YCbCr_420_SP;
    rga_src.fd              = pstDrmBuf_src->s32Fd;
    rga_src.virAddr         = pstDrmBuf_src->virAddr;
    rga_src.format          = RK_FORMAT_YCbCr_420_SP;
    rga_dst.bufferSize      = pstDrmBuf_src->u32Size;


    s32Ret = RgaBlit(&rga_src, &rga_dst, NULL);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "RgaBlit fail! [err=%#x]\n", s32Ret);
        return SV_SUCCESS;
    }

    return SV_SUCCESS;
}

void mpp_vdec_DoPlayback(void *pvArg)
{
    sint32 s32Ret;
    sint32 s32ViChn = 0;
    sint32 s32VpssGrp = 0;
    sint32 s32VdecChn = 0;
    MB_IMAGE_INFO_S *pstMb_Info = (MB_IMAGE_INFO_S *)pvArg;

    s32Ret = pthread_detach(pthread_self());
    if (s32Ret != 0)
    {
        pthread_exit(NULL); // 显式退出
    }

    mpp_vdec_SetPlayback(SV_TRUE, pstMb_Info->u32Width, pstMb_Info->u32Height);
}

void mpp_vdec_CleanBuffer()
{
    sint32 i = 0;
    VDEC_DRM_BUF_INFO_S *pstDrmBuf = m_stVdecInfo.astDrmBuf;

    for (i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        pstDrmBuf->enBufStatus = VDEC_BUF_WRITE;
        pstDrmBuf++;
    }
    m_stVdecInfo.s32WriteBufIdx = 0;
    m_stVdecInfo.s32ReadBufIdx = 0;
}

/******************************************************************************
 * 函数功能: 解码线程
 * 输入参数: 模块参数
 * 输出参数: 无
 * 返回值  : NULL
 * 注意    : 无
 *****************************************************************************/
static void * mpp_vdec_DecodeBody(void *pvArg)
{
    sint32 s32Ret = -1;
    MEDIA_BUFFER mb = NULL;
    MPP_VDEC_CHN_CFG_S *pstVdecChnInfo = (MPP_VDEC_CHN_CFG_S *)pvArg;
    sint32 s32Fd = pstVdecChnInfo->s32VdecFd;
    char *pData = NULL;
    uint32 u32Size = 0, u32Serial = 0;
    sint32 s32MaxFd = 0;
    static fd_set fdSet = {0};
    struct timeval timeout;
    long long s64CurTime = 0;
    long long s64LastTime = 0;
    VDEC_DRM_BUF_INFO_S stDrmBuf_src = {0};
    SV_RECT_S stRgn_dst, stRgn_src;
    MB_IMAGE_INFO_S stMb_Info;
    uint8 u8LastIndex = 0;
    uint8 u8CurIndex = 0;
    SFIFO_MSHEAD stPacketHead = {0};
    SFIFO_MDADDR stMsAddr = {0};
    struct timeval tv = {0};
    SV_BOOL bDoPlayback = SV_FALSE;
    uint32 u32FrameCnt = 0;
    uint32 u32Cnt = 0;
    uint32 u32SkipCnt = 0;
    uint32 u32ErrorCnt = 0;
    SV_BOOL bDecoded = SV_FALSE;

    s32Ret = prctl(PR_SET_NAME, "mpp_vdec_DecodeBody");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }
    print_level(SV_WARN, "decode  fd=%d\n",s32Fd);

    //print_level(SV_WARN, "pstVdecChnInfo->bStart=%d\n",pstVdecChnInfo->bStart);
    while(SV_TRUE == pstVdecChnInfo->bStart)
    {
        FD_ZERO(&fdSet);
        FD_SET(s32Fd, &fdSet);
        s32MaxFd = s32Fd + 1;
        timeout.tv_sec = 0;
        timeout.tv_usec = 200000;//500000;
        s32Ret = select(s32MaxFd, &fdSet, NULL, NULL, &timeout);
        if(s32Ret < 0)
        {
            u32FrameCnt = 0;
            if(errno != EINTR)
            {
                print_level(SV_ERROR, "select failed %d\n",s32Fd);
            }
        }
        else if (0 == s32Ret)
        {
            u32FrameCnt = 0;
            if (bDecoded && ++u32Cnt >= 3)
            {
                u32Cnt = 0;
                bDecoded = SV_FALSE;
                bDoPlayback = SV_FALSE;
                mpp_vdec_CleanBuffer();
                print_level(SV_WARN, "select timeout, clean buffer\n");
            }
        }
        else if(FD_ISSET(s32Fd,&fdSet))
        {
            u32Cnt = 0;
            //print_level(SV_WARN, "select success\n");
            if (u32SkipCnt < 5)
            {
                //bFirstIn = SV_FALSE;
                u32SkipCnt ++;
                print_level(SV_WARN, "sleep 100 ms\n");
                sleep_ms(100);
                continue;
            }
            bDecoded = SV_TRUE;
            //s64LastTime = microtime();

            /* 获取解码数据 */
            //mb = RK_MPI_SYS_GetMediaBuffer(RK_ID_VDEC, pstVdecChnInfo->s32VdecChnId, 500);
            mb = RK_MPI_SYS_GetMediaBuffer(RK_ID_VDEC, pstVdecChnInfo->s32VdecChnId, 200);
            if (mb == RK_NULL)
            {
                print_level(SV_ERROR, "RK_MPI_SYS_GetMediaBuffer failed\n");
                continue;
            }

            /*******************************************************************************************************
             同步DRM，经过耗时测试，加上RK_MPI_MB_BeginCPUAccess和RK_MPI_MB_EndCPUAccess，这里会多出700多us
             后面的rga操作耗时也会从3000多us变成6000多us，有时候会去到20000多us，去掉测试也没发现问题，这里先去掉
            ********************************************************************************************************/
            //RK_MPI_MB_BeginCPUAccess(mb, RK_FALSE);
            pData  = RK_MPI_MB_GetPtr(mb);
            if(NULL == pData)
            {
                print_level(SV_ERROR, "RK_MPI_MB_GetPtr fail\n");
                continue;
            }
            u32Size = RK_MPI_MB_GetSize(mb);
            //RK_MPI_MB_EndCPUAccess(mb, RK_FALSE);

            s32Ret = RK_MPI_MB_GetImageInfo(mb, &stMb_Info);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_WARN, "RK_MPI_MB_GetImageInfo mb fail! [err=%d]\n", s32Ret);
                goto release;
            }

#if (BOARD == BOARD_DMS31V2 || BOARD == DMS31SDK || BOARD == BOARD_ADA32V2 || BOARD == ADA32SDK)
#if 0
            if ((stMb_Info.u32Width != 1920 && stMb_Info.u32Width != 1080) || (stMb_Info.u32Height != 1920 && stMb_Info.u32Height != 1080))
            {
                if (++u32ErrorCnt >= 10)
                {
                    u32ErrorCnt = 0;
                    print_level(SV_WARN, "w: %d, h: %d is invalid!\n", stMb_Info.u32Width, stMb_Info.u32Height);
                }
                goto release;
            }
#endif
            /* 解绑VI-VPSS，绑定VDEC-VPSS，需要在调用RK_MPI_SYS_GetMediaBuffer接口获取到VDEC数据之后才能进行，如果先进行绑定操作，RK_MPI_SYS_GetMediaBuffer会一直获取不到数据 */
            if (!bDoPlayback)
            {
                //print_level(SV_INFO,"w=%d,h=%d\n",stMb_Info.u32Width, stMb_Info.u32Height);
                pthread_t thread;
                s32Ret = pthread_create(&thread, NULL, mpp_vdec_DoPlayback, &stMb_Info);
                if (s32Ret < 0)
                {
                    print_level(SV_ERROR, "pthread_create failed. [err: %s]\n", strerror(errno));
                    continue;
                }
                bDoPlayback = SV_TRUE;
            }
#endif
            /* RGA拷贝一份DRM数据 */
            pthread_mutex_lock(&m_stVdecInfo.mutexLock);
            stRgn_dst.s32X = 0;
            stRgn_dst.s32Y = 0;
            stRgn_dst.u32Width = m_stVdecInfo.u32Width;
            stRgn_dst.u32Height = m_stVdecInfo.u32Height;

            stRgn_src.s32X = 0;
            stRgn_src.s32Y = 0;
            stRgn_src.u32Width = stMb_Info.u32Width;
            stRgn_src.u32Height = stMb_Info.u32Height;
            stDrmBuf_src.s32Fd = RK_MPI_MB_GetFD(mb);
            stDrmBuf_src.virAddr = RK_MPI_MB_GetPtr(mb);
            stDrmBuf_src.u32Width = stMb_Info.u32Width;
            stDrmBuf_src.u32Height = stMb_Info.u32Height;
            stDrmBuf_src.u32HorStride = stMb_Info.u32HorStride;
            stDrmBuf_src.u32VerStride = stMb_Info.u32VerStride;
            stDrmBuf_src.u32Size  = RK_MPI_MB_GetSize(mb);

            u8CurIndex = (m_stVdecInfo.s32WriteBufIdx+1) % VDEC_DRM_BUF_NUM;
            if( VDEC_BUF_WRITE == m_stVdecInfo.astDrmBuf[u8CurIndex].enBufStatus)
            {
                u8LastIndex = u8CurIndex;
            }
            else
            {
                goto skip;
            }

            s32Ret = mpp_vdec_copy(&m_stVdecInfo.astDrmBuf[u8LastIndex], &stDrmBuf_src, &stRgn_dst, &stRgn_src);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_WARN, "mpp_vdec_copy fail! [err=%d]\n,", s32Ret);
                goto skip;
            }

            //print_level(SV_INFO, "write buf id: %d\n", u8LastIndex);
            m_stVdecInfo.astDrmBuf[u8LastIndex].enBufStatus = VDEC_BUF_READ;
            m_stVdecInfo.astHeapBuf[u8LastIndex].enBufStatus = VDEC_HEAP_BUF_READ;
            m_stVdecInfo.s32WriteBufIdx = u8LastIndex;
            u32FrameCnt++;
            #if 0
            s64CurTime = microtime();
            print_level(SV_DEBUG, "decode frame use time cur %lld next %lld %lld len %u w %u h%u imtype%d\n",\
                s64CurTime,s64LastTime,(s64CurTime - s64LastTime),stMsAddr.au32Len[0],stPacketHead.width,stPacketHead.height,stMb_Info.enImgType);
            #endif

skip:
            pthread_mutex_unlock(&m_stVdecInfo.mutexLock);

release:;
            s32Ret = RK_MPI_MB_ReleaseBuffer(mb);
            if(s32Ret != RK_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_MB_ReleaseBuffer failed. [err=%#x]\n", s32Ret);
                sleep_ms(2);
                continue;
            }
        }

    }
    print_level(SV_WARN, "decode exit\n");

    return NULL;
}

/******************************************************************************
 * 函数功能: 主监控线程
 * 输入参数: 模块参数
 * 输出参数: 无
 * 返回值  : NULL
 * 注意    : 无
 *****************************************************************************/
void * mpp_vdec_MainBody(void *pvArg)
{
    sint32 s32Ret = -1, i = 0;
    MPP_VDEC_INFO_S *pstVdecInfo = (MPP_VDEC_INFO_S *)pvArg;
    pthread_t thread;
    pthread_attr_t     attr;

    s32Ret = prctl(PR_SET_NAME, "mpp_vdec_MainBody");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    while(pstVdecInfo->bRunning)
    {
        for(i=0; i<VIDEO_VDEC_CHN_MAX; i++)
        {
            if((SV_FALSE == pstVdecInfo->astVdecChn[i].bStart)
                && (SV_TRUE == pstVdecInfo->astVdecChn[i].bEnable))
            {
                pstVdecInfo->astVdecChn[i].bStart = SV_TRUE;
                pthread_attr_init(&attr);
                pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
                s32Ret = pthread_create(&thread, &attr, mpp_vdec_DecodeBody, ((void *)(&pstVdecInfo->astVdecChn[i])));
                if (s32Ret < 0)
                {
                    print_level(SV_ERROR, "pthread_create for client failed. [err: %s]\n", strerror(errno));
                    continue;
                }
            }
        }
        sleep_ms(100);
    }

    return NULL;
}

/******************************************************************************
 * 函数功能: vdec初始化
 * 输入参数: pstVdecConf -- 通道配置信息
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32  mpp_vdec_Init(MPP_VDEC_CONF_S *pstVdecConf)
{
    sint32 s32Ret = -1, i;
    sint32 s32DevFd = -1;
    sint32 s32QueId = 0;
    uint32 u32Width, u32Height;
    VDEC_DRM_BUF_INFO_S *pstDrmBuf = m_stVdecInfo.astDrmBuf;
    VDEC_HEAP_BUF_INFO_S *pstHeapBuf = m_stVdecInfo.astHeapBuf;
    void **prgactx = &m_stVdecInfo.stRgaCtx;

    s32Ret = pthread_mutex_init(&m_stVdecInfo.mutexLock, NULL);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "pthread_mutex_init failed! [err=%d]\n", s32Ret);
        return ERR_SYS_NOTREADY;
    }

    /* 打开显卡 */
    s32DevFd = open(MPP_FRAMEBUFFER_FD, O_RDWR | O_CLOEXEC);
    if(s32DevFd <= 0)
    {
        print_level(SV_ERROR, "open %s fail! [err=%#x]\n", MPP_FRAMEBUFFER_FD, s32DevFd);
        return SV_FAILURE;
    }

    /* 分配drm */
    u32Width  = pstVdecConf->u32Width;
    u32Height = pstVdecConf->u32Height;
    for(i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        s32Ret = vdec_drm_create_fb(s32DevFd, pstDrmBuf, u32Width, u32Height, DRM_FORMAT_NV12);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "drm_create_fb fail! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        pstDrmBuf->enBufStatus = VDEC_BUF_WRITE;
        pstDrmBuf++;
    }

    /* 分配堆 */
    for(i = 0; i < VDEC_HEAP_BUF_NUM; i++)
    {
        s32Ret = vdec_heap_create(pstHeapBuf, u32Width, u32Height, DRM_FORMAT_NV12);
        if (s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "vdec_heap_create fail! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        pstHeapBuf->enBufStatus = VDEC_HEAP_BUF_WRITE;
        pstHeapBuf++;
    }

    /* 初始化RGA */
    RgaInit(prgactx);
    if(prgactx == NULL)
    {
        print_level(SV_ERROR, "RgaInit fail! \n");
        return SV_FAILURE;
    }

    m_stVdecInfo.u32Width = u32Width;
    m_stVdecInfo.u32Height = u32Height;
    m_stVdecInfo.s32DevFd = s32DevFd;
    m_stVdecInfo.u32ChnNum = pstVdecConf->u32ChnNum;
    m_stVdecInfo.s32QueId = s32QueId;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: vdec去初始化
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_Fini(void)
{
    sint32 s32Ret = 0, i;
    sint32 s32DevFd = m_stVdecInfo.s32DevFd;
    VDEC_DRM_BUF_INFO_S *pstDrmBuf = m_stVdecInfo.astDrmBuf;
    VDEC_HEAP_BUF_INFO_S *pstHeapBuf = m_stVdecInfo.astHeapBuf;

    for(i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        s32Ret = vdec_drm_destroy_fb(s32DevFd, pstDrmBuf);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "drm_destroy_fb fail! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        memset(pstDrmBuf, 0x00, sizeof(VDEC_DRM_BUF_INFO_S));
        pstDrmBuf++;
    }

    for(i = 0; i < VDEC_HEAP_BUF_NUM; i++)
    {
        s32Ret = vdec_heap_destroy(pstHeapBuf);
        if (s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "vdec_heap_destroy fail! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        memset(pstHeapBuf, 0x00, sizeof(VDEC_HEAP_BUF_INFO_S));
        pstHeapBuf++;
    }

    close(s32DevFd);
    m_stVdecInfo.s32DevFd = -1;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 启动解码模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_Start(void)
{
    sint32 s32Ret = 0;
    pthread_t pMainTid = 0;

    pthread_attr_t attr;
    struct sched_param params;
    pthread_attr_init(&attr);
    pthread_attr_getschedparam(&attr, &params);
    print_level(SV_INFO, "sched_priority: %d\n", params.sched_priority);
    params.sched_priority = 20;
    pthread_attr_setschedparam(&attr, &params);
    m_stVdecInfo.bRunning = SV_TRUE;

    s32Ret = pthread_create(&pMainTid, NULL, mpp_vdec_MainBody, &m_stVdecInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VDEC failed! \n");
        return s32Ret;
    }
    m_stVdecInfo.pMainTid = pMainTid;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 结束解码模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_Stop(void)
{
    sint32 s32Ret = 0;
    void * pvRetval = NULL;
    m_stVdecInfo.bRunning = SV_FALSE;

    s32Ret = pthread_join(m_stVdecInfo.pMainTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VENC failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 根据虚拟地址获取FD文件描述符
 * 输入参数: pvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : DRMbuffer fd
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_GetFD(void *pvBuf)
{
    int i = 0;
    sint32 s32DrmFd = 0;

    if(pvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    for(i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        if(m_stVdecInfo.astDrmBuf[i].virAddr == pvBuf)
        {
            s32DrmFd = m_stVdecInfo.astDrmBuf[i].s32Fd;
            break;
        }
    }
    return s32DrmFd;
}

/******************************************************************************
 * 函数功能: 根据虚拟地址获取缓存块大小
 * 输入参数: pvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : DRMbuffer fd
 * 注意    : 无
 *****************************************************************************/
uint32 mpp_vdec_GetSize(void *pvBuf)
{
    int i = 0;
    uint32 u32Size = 0;

    if(pvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    for(i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        if(m_stVdecInfo.astDrmBuf[i].virAddr == pvBuf)
        {
            u32Size = m_stVdecInfo.astDrmBuf[i].u32Size;
            break;
        }
    }

    return u32Size;
}


/******************************************************************************
 * 函数功能: 获取DRM虚拟地址，显示绑定drm需要
 * 输入参数: s32Num -- 对应块
 * 输出参数: ppvBuf -- 数据指针
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vdec_GetDrmAddr(sint32 s32Num, void **ppvBuf)
{
    void *pbmp = NULL;

    if(ppvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    if(s32Num > VDEC_DRM_BUF_NUM)
    {
        return ERR_ILLEGAL_PARAM;
    }

    pthread_mutex_lock(&m_stVdecInfo.mutexLock);

    if(NULL == m_stVdecInfo.astDrmBuf[s32Num].virAddr)
    {
        pthread_mutex_unlock(&m_stVdecInfo.mutexLock);
        return ERR_NULL_PTR;
    }
    pbmp = m_stVdecInfo.astDrmBuf[s32Num].virAddr;
    *ppvBuf = pbmp;
    pthread_mutex_unlock(&m_stVdecInfo.mutexLock);
    return SV_SUCCESS;
}

sint32 mpp_vdec_SetPlayback(SV_BOOL bPlayback, uint32 width, uint32 height)
{
    sint32 s32Ret = 0, i = 0;
    sint32 s32ViChn = 0;
    sint32 s32VpssGrp = 0;
    sint32 s32VdecChn = 0;
    VDEC_DRM_BUF_INFO_S *pstDrmBuf = m_stVdecInfo.astDrmBuf;
    static SV_BOOL bPlay = SV_FALSE;
    Video_Param_S stVpssInAttr = {0};
    stVpssInAttr.width = width;
    stVpssInAttr.height = height;

    print_level(SV_INFO, "---start playback---\n");
    //print_level(SV_INFO, "width=%d, height=%d, bPlay=%d, bPlayback=%d\n", width, height, bPlay, bPlayback);

    if (!bPlay && bPlayback)
    {
        print_level(SV_INFO, "---start playback---\n");
        s32Ret = mpp_sys_ViVpssUnBind(s32ViChn, s32VpssGrp);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_ViVpssUnBind failed![%d %d]\n", s32ViChn, s32VpssGrp);
            return;
        }
        //回播时修改vpss入口通道宽高
        s32Ret = mpp_vpss_ResizeGrpInAttr(SV_TRUE, &stVpssInAttr);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "ResizeGrpInAttr failed!\n");
            return;
        }

        s32Ret = mpp_sys_VdecVpssBind(s32VdecChn, s32VpssGrp);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_ViVpssUnBind failed![%d %d]\n", s32VdecChn, s32VpssGrp);
            return;
        }

        mpp_vi_SetPlayback(SV_TRUE);
        bPlay = SV_TRUE;
    }
    else if (bPlay && !bPlayback)
    {
        print_level(SV_INFO, "---stop playback---\n");
        mpp_vi_SetPlayback(SV_FALSE);

        s32Ret = mpp_sys_VdecVpssUnBind(s32ViChn, s32VpssGrp);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_ViVpssUnBind failed![%d %d]\n", s32ViChn, s32VpssGrp);
            return SV_FAILURE;
        }

        sleep_ms(100);
        //停止回播时改回默认vpss入口通道宽高
        s32Ret = mpp_vpss_ResizeGrpInAttr(SV_FALSE, &stVpssInAttr);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "ResizeGrpInAttr failed!\n");
            return;
        }

        s32Ret = mpp_sys_ViVpssBind(s32VdecChn, s32VpssGrp);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_ViVpssUnBind failed![%d %d]\n", s32VdecChn, s32VpssGrp);
            return SV_FAILURE;
        }
        bPlay = SV_FALSE;
    }

    for (i = 0; i < VDEC_DRM_BUF_NUM; i++)
    {
        pstDrmBuf->enBufStatus = VDEC_BUF_WRITE;
        pstDrmBuf++;
    }
    m_stVdecInfo.s32WriteBufIdx = 0;
    m_stVdecInfo.s32ReadBufIdx = 0;

    return SV_SUCCESS;
}

