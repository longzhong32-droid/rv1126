/******************************************************************************
Copyright (C) 2017-2019 广州敏视数码科技有限公司版权所有.

文件名：mpp_venc.c

作者: 许家铭    版本: v1.0.0(初始版本号)   日期: 2021-04-26

文件功能描述: 封装RK MPP视频编码模块功能

其他: // 其他内容说明

版本: v1.0.0(最新版本号)

历史记录: // 修改历史记录列表,每条记录应包括修改日期,作者及修改内容简述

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

#include "print.h"
#include "common.h"
#include "rkmedia_api.h"
#include "mpp_com.h"
#include "mpp_sys.h"
#include "mpp_venc.h"
#include "media.h"
#include "mpp_vi.h"

#define MPP_VENC_MAX_PACKS  (STREAM_MAX_PACKS / 2)  /* 一帧码流最大的包个数 */

/* 视频编码通道状态信息 */
typedef struct tagVencChn_S
{
    VENC_CHN    VeChnId;        /* 编码通道ID */
    SV_BOOL     bCreated;       /* 是否已创建 */
    SV_BOOL     bEnable;        /* 是否使能编码 */
    sint32      s32VencFd;      /* 通道设备文件句柄 */
    //VENC_STREAM_BUF_INFO_S stStreamBufInfo; /* 通道底层Buffer信息 */
} MPP_VENC_CHN_S;

/* 视频编码模块控制信息 */
typedef struct tagVencInfo_S
{
    uint32      u32ChnNum;      /* 视频源通道数目 */
    VIDEO_MODE_EE   enVideoMode[VIODE_MAX_CHN];/* 视频制式 */
    ENCODE_E    enMainEncode;   /* 主码流编码格式 */
    ENCODE_E    enSubEncode;    /* 子码流编码格式 */
    SV_BOOL     bColor2Grey;    /* 是否使能彩色转灰色处理(用于夜视) */
    MPP_VENC_CHN_S  astPriChn[VIODE_MAX_CHN];   /* 主码流编码通道 */
    MPP_VENC_CHN_S  astSecChn[VIODE_MAX_CHN];   /* 次码流编码通道 */
    MPP_VENC_CHN_S  astSnap0Chn[VIODE_MAX_CHN]; /* 图片主流编码通道 */
    MPP_VENC_CHN_S  astSnap1Chn[VIODE_MAX_CHN]; /* 图片次流编码通道 */
    sint32      s32MaxVencFd;   /* 视频编码通道设备文件句柄最大值 */
    //VENC_PACK_S *pstPack;       /* 帧码流包 */
    MEDIA_DATA_CALLBACK pfDataCallback; /* 媒体流数据回调函数指针 */
    uint32      u32MainTid;     /* 视频编码线程ID */
    uint32      u32SnapTid;     /* 图片编码线程ID */
    SV_BOOL     bRunning;       /* 线程是否正在运行 */
    SV_BOOL     bException;     /* 线程是否出现异常 */
    pthread_mutex_t mutexLock;  /* 通道操作线程互斥锁 */
    fd_set      static_fds;     /* 编码通道静态select fds */
} MPP_VENC_INFO_S;

MPP_VENC_INFO_S m_stVencInfo = {0};     /* 视频编码控制信息 */

void * mpp_venc_MainBody(void *pvArg);
void * mpp_venc_SnapBody(void *pvArg);
sint32 mpp_venc_GetStream(STREAM_TYPE_E enStreamType, sint32 s32Chn, sint32 s32MaxFrmNum);


static sint32 mpp_venc_Setfps(VIDEO_MODE_EE enVideoMode)
{
    sint32 fps = 0;
    switch(enVideoMode)
    {
        case VIDEO_MODE_1080P30:
        case VIDEO_MODE_720P30:
        case VIDEO_MODE_NTSC:
            fps = 30;
            break;
        case VIDEO_MODE_1080P25:
        case VIDEO_MODE_720P25:
        case VIDEO_MODE_PAL:
        default:
            fps = 25;
            break;
    }

    fps = 25;

    return fps;
}

/******************************************************************************
 * 函数功能: 初始化VENC模块
 * 输入参数: pstVencConf --- 视频编码配置参数
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_NULL_PTR - 传入参数指针为NULL
             ERR_ILLEGAL_PARAM - 传入参数非法
             ERR_EXIST - 编码通道组或通道已存在
             ERR_SYS_NOTREADY - 系统未初始化
             ERR_NOT_PERM - 操作不允许
             ERR_NOMEM - 内存不足
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Init(MPP_VENC_CONF_S *pstVencConf)
{

    RK_S32 s32Ret = 0, i;
    RK_S32 s32Chn = 0;
    //VENC_PACK_S *pstPack = NULL;
    uint8 eSceneMode = 0;

    if (NULL == pstVencConf || NULL == pstVencConf->pfDataCallback)
    {
        return ERR_NULL_PTR;
    }

    if (0 == pstVencConf->u32ChnNum || pstVencConf->u32ChnNum > VIM_MAX_CHN_NUM)
    {
        return ERR_ILLEGAL_PARAM;
    }

    m_stVencInfo.u32ChnNum = pstVencConf->u32ChnNum;
    for (i = 0; i < pstVencConf->u32ChnNum; i++)
    {
        s32Chn = i;
        m_stVencInfo.enVideoMode[s32Chn] = pstVencConf->enVideoMode;
        print_level(SV_INFO, "enVideoMode:%d\n", m_stVencInfo.enVideoMode[s32Chn]);
        if(pstVencConf->stPriVencAttr.enEncode == VIDEO_ENCODE_MJPEG)
        {
            s32Ret = mpp_venc_MJpegCreateChn(STREAM_TYPE_PRI, s32Chn, &pstVencConf->stPriVencAttr);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_venc_H264CreateChn PriChn=%d failed! [err=%d]\n", s32Chn, s32Ret);
                return s32Ret;
            }
        }
        else
        {
            s32Ret = mpp_venc_H264CreateChn(STREAM_TYPE_PRI, s32Chn, &pstVencConf->stPriVencAttr);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_venc_H264CreateChn PriChn=%d failed! [err=%d]\n", s32Chn, s32Ret);
                return s32Ret;
            }
        }

        s32Ret = mpp_venc_EnableChn(STREAM_TYPE_PRI, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_EnableChn pri ch%d failed. [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA32IR \
    || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
        s32Ret = mpp_venc_H264CreateChn(STREAM_TYPE_SEC, s32Chn, &pstVencConf->stSecVencAttr);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_H264CreateChn SecChn=%d failed! [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

        s32Ret = mpp_venc_EnableChn(STREAM_TYPE_SEC, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_EnableChn sec ch%d failed. [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }
#endif

        s32Ret = mpp_venc_JpegCreateChn(STREAM_TYPE_SNAP0, s32Chn, &pstVencConf->stJpegVencAttr);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_JpegCreateChn Sanp0Chn=%d failed! [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

        s32Ret = mpp_venc_EnableChn(STREAM_TYPE_SNAP0, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_EnableChn snap ch%d failed. [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }
    }

    s32Ret = pthread_mutex_init(&m_stVencInfo.mutexLock, NULL);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "pthread_mutex_init failed! [err=%d]\n", s32Ret);
        return ERR_SYS_NOTREADY;
    }

    m_stVencInfo.enMainEncode = pstVencConf->stPriVencAttr.enEncode;
    m_stVencInfo.enSubEncode = pstVencConf->stSecVencAttr.enEncode;
    m_stVencInfo.pfDataCallback = pstVencConf->pfDataCallback;
    m_stVencInfo.u32MainTid = 0;
    m_stVencInfo.u32SnapTid = 0;
    m_stVencInfo.bRunning = SV_FALSE;
    m_stVencInfo.bException = SV_FALSE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 去初始化VENC模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_UNEXIST - 编码通道不存在
             ERR_SYS_NOTREADY - 系统未初始化
             ERR_NOT_PERM - 操作不允许
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Fini()
{
    RK_S32 s32Ret = 0, i;
    RK_S32 s32Chn = 0;

    for (i = 0; i < m_stVencInfo.u32ChnNum; i++)
    {
        s32Chn = i;
        s32Ret = mpp_venc_DisableChn(STREAM_TYPE_PRI, s32Chn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_WARN, "mpp_venc_DisableChn PriChn=%d failed! [err=%d]\n", s32Chn, s32Ret);
        }

        s32Ret = mpp_venc_H264DestroyChn(STREAM_TYPE_PRI, s32Chn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_H264DestroyChn PriChn=%d failed! [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }


        s32Ret = mpp_venc_DisableChn(STREAM_TYPE_SNAP0, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_EnableChn snap ch%d failed. [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

        s32Ret = mpp_venc_JpegDestroyChn(STREAM_TYPE_SNAP0, s32Chn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_JpegDestroyChn Snap0Chn=%d failed! [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

        //s32Ret = mpp_venc_DisableChn(STREAM_TYPE_SNAP1, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_EnableChn snap ch%d failed. [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }

        //s32Ret = mpp_venc_JpegDestroyChn(STREAM_TYPE_SNAP1, s32Chn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_venc_JpegDestroyChn Snap1Chn=%d failed! [err=%d]\n", s32Chn, s32Ret);
            return s32Ret;
        }
    }

    pthread_mutex_destroy(&m_stVencInfo.mutexLock);
    //free(m_stVencInfo.pstPack);
    //m_stVencInfo.pstPack = NULL;
    m_stVencInfo.pfDataCallback = NULL;
    m_stVencInfo.s32MaxVencFd = 0;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 启动VENC模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Start()
{
    sint32 s32Ret = 0;
    uint32 u32MainTid = 0;
    uint32 u32SnapTid = 0;

    pthread_attr_t attr;
    struct sched_param params;
    pthread_attr_init(&attr);
    pthread_attr_getschedparam(&attr, &params);
    print_level(SV_INFO, "sched_priority: %d\n", params.sched_priority);
    params.sched_priority = 20;
    pthread_attr_setschedparam(&attr, &params);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);       //设置为分离线程

    m_stVencInfo.bRunning = SV_TRUE;
    m_stVencInfo.bException = SV_FALSE;
    s32Ret = pthread_create(&u32MainTid, &attr, mpp_venc_MainBody, &m_stVencInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VENC failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }

    s32Ret = pthread_create(&u32SnapTid, &attr, mpp_venc_SnapBody, &m_stVencInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VENC failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }

    m_stVencInfo.u32MainTid = u32MainTid;
    m_stVencInfo.u32SnapTid = u32SnapTid;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 停止VENC模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Stop()
{
    sint32 s32Ret = 0;
    void * pvRetval = NULL;

    m_stVencInfo.bRunning = SV_FALSE;
    //s32Ret = pthread_join(m_stVencInfo.u32MainTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VENC failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    //s32Ret = pthread_join(m_stVencInfo.u32SnapTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VENC failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VENC模块线程体
 * 输入参数: pstVencInfo --- 视频编码控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_venc_MainBody(void *pvArg)
{
    sint32 s32Ret = 0, i;
    fd_set read_fds, static_fds;
    struct timeval timeout = {2, 0};
    MPP_VENC_INFO_S *pstVencInfo = (MPP_VENC_INFO_S *)pvArg;

    s32Ret = prctl(PR_SET_NAME, "mpp_venc_body");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    FD_ZERO(&static_fds);
    for (i = 0; i < pstVencInfo->u32ChnNum; i++)
    {
        if (pstVencInfo->astPriChn[i].bCreated)
        {
            FD_SET(pstVencInfo->astPriChn[i].s32VencFd, &static_fds);
        }

        if (pstVencInfo->astSecChn[i].bCreated)
        {
            FD_SET(pstVencInfo->astSecChn[i].s32VencFd, &static_fds);
        }
    }
    print_level(SV_INFO, "++mpp_venc_MainBody start\n");
    while (pstVencInfo->bRunning)
    {
        read_fds = static_fds;
        timeout.tv_sec = 2;

        s32Ret = select(pstVencInfo->s32MaxVencFd + 1, &read_fds, NULL, NULL, &timeout);
        if (s32Ret <= 0)
        {
            print_level(SV_WARN, "venc select timeout or err. [ret=%d]\n", s32Ret);
            sleep_ms(3);
            continue;
        }

        pthread_mutex_lock(&pstVencInfo->mutexLock);
        for (i = 0; i < pstVencInfo->u32ChnNum; i++)
        {
            if (pstVencInfo->astPriChn[i].bCreated && pstVencInfo->astPriChn[i].bEnable)
            {

                if (FD_ISSET(pstVencInfo->astPriChn[i].s32VencFd, &read_fds))
                {
                    s32Ret = mpp_venc_GetStream(STREAM_TYPE_PRI, i, 10);
                    if (SV_SUCCESS != s32Ret)
                    {
                        print_level(SV_ERROR, "venc get Pri Stream ch:%d failed! [ret=%d]\n", i, s32Ret);
                        pstVencInfo->bException = SV_TRUE;
                    }
                }
            }

            if (pstVencInfo->astSecChn[i].bCreated && pstVencInfo->astSecChn[i].bEnable)
            {
                if (FD_ISSET(pstVencInfo->astSecChn[i].s32VencFd, &read_fds))
                {
                    s32Ret = mpp_venc_GetStream(STREAM_TYPE_SEC, i, 10);
                    if (SV_SUCCESS != s32Ret)
                    {
                        print_level(SV_ERROR, "venc get Sec Stream ch:%d failed! [ret=%d]\n", i, s32Ret);
                        pstVencInfo->bException = SV_TRUE;
                    }
                }
            }
        }

        pthread_mutex_unlock(&pstVencInfo->mutexLock);
    }
    print_level(SV_INFO, "++mpp_venc_MainBody end\n");
    return NULL;
}

/******************************************************************************
 * 函数功能: VENC模块线程体
 * 输入参数: pstVencInfo --- 视频编码控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_venc_SnapBody(void *pvArg)
{
    sint32 s32Ret = 0, i;
    fd_set read_fds;
    struct timeval timeout = {2, 0};
    time_t lastSnap0Time[4] = {0}, lastSnap1Time[4] = {0}, tNow;
    MPP_VENC_INFO_S *pstVencInfo = (MPP_VENC_INFO_S *)pvArg;

    s32Ret = prctl(PR_SET_NAME, "mpp_snap_body");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    FD_ZERO(&pstVencInfo->static_fds);
    for (i = 0; i < pstVencInfo->u32ChnNum; i++)
    {
        if (pstVencInfo->astSnap0Chn[i].bCreated)
        {
            FD_SET(pstVencInfo->astSnap0Chn[i].s32VencFd, &pstVencInfo->static_fds);
        }

        if (pstVencInfo->astSnap1Chn[i].bCreated)
        {
            FD_SET(pstVencInfo->astSnap1Chn[i].s32VencFd, &pstVencInfo->static_fds);
        }
    }
    while (pstVencInfo->bRunning)
    {
        read_fds = pstVencInfo->static_fds;
        timeout.tv_sec = 0;
        timeout.tv_usec = 500000;
        s32Ret = select(pstVencInfo->s32MaxVencFd + 1, &read_fds, NULL, NULL, &timeout);
        if (s32Ret < 0)
        {
            print_level(SV_WARN, "venc select err. [ret=%d]\n", s32Ret);
            sleep_ms(30);
            continue;
        }

        pthread_mutex_lock(&pstVencInfo->mutexLock);
        tNow = time(NULL);
        for (i = 0; i < pstVencInfo->u32ChnNum; i++)
        {
            if (pstVencInfo->astSnap0Chn[i].bCreated)
            {
                if (FD_ISSET(pstVencInfo->astSnap0Chn[i].s32VencFd, &read_fds) || lastSnap0Time[i] != tNow)
                {
                    lastSnap0Time[i] = tNow;
                    s32Ret = mpp_venc_GetStream(STREAM_TYPE_SNAP0, i, 1);
                    if (SV_SUCCESS != s32Ret)
                    {
                        print_level(SV_ERROR, "venc get Snap Stream ch:%d failed! [ret=%d]\n", i, s32Ret);
                        pstVencInfo->bException = SV_TRUE;
                    }
                }
            }

            if (pstVencInfo->astSnap1Chn[i].bCreated)
            {
                if (FD_ISSET(pstVencInfo->astSnap1Chn[i].s32VencFd, &read_fds) || lastSnap1Time[i] != tNow)
                {

                    lastSnap1Time[i] = tNow;
                    s32Ret = mpp_venc_GetStream(STREAM_TYPE_SNAP1, i, 1);
                    if (SV_SUCCESS != s32Ret)
                    {
                        print_level(SV_ERROR, "venc get Snap1 Stream ch:%d failed! [ret=%d]\n", i, s32Ret);
                        pstVencInfo->bException = SV_TRUE;
                    }
                }
            }
        }
        pthread_mutex_unlock(&pstVencInfo->mutexLock);
    }
    return NULL;
}
#if 0
/******************************************************************************
 * 函数功能: 获取H264编码的数据包类型
 * 输入参数: enNaluType --- 海思的数据包类型值
 * 输出参数: 无
 * 返回值  : 数据包类型
 * 注意    : 无
 *****************************************************************************/
PACK_TYPE_E mpp_venc_GetH264PackType(H264E_NALU_TYPE_E enNaluType)
{
    switch (enNaluType)
    {
        case H264E_NALU_ISLICE:
        case H264E_NALU_IDRSLICE:
            return PACK_TYPE_ISLICE;

        case H264E_NALU_PSLICE:
            return PACK_TYPE_PSLICE;

        case H264E_NALU_SEI:
            return PACK_TYPE_SEI;

        case H264E_NALU_SPS:
            return PACK_TYPE_SPS;

        case H264E_NALU_PPS:
            return PACK_TYPE_PPS;

        default:
            return PACK_TYPE_BUTT;
    }
}

/******************************************************************************
 * 函数功能: 获取H265编码的数据包类型
 * 输入参数: enNaluType --- 海思的数据包类型值
 * 输出参数: 无
 * 返回值  : 数据包类型
 * 注意    : 无
 *****************************************************************************/
PACK_TYPE_E mpp_venc_GetH265PackType(H265E_NALU_TYPE_E enNaluType)
{
    switch (enNaluType)
    {
        case H265E_NALU_ISLICE:
        case H265E_NALU_IDRSLICE:
            return PACK_TYPE_ISLICE;

        case H265E_NALU_PSLICE:
            return PACK_TYPE_PSLICE;

        case H265E_NALU_SEI:
            return PACK_TYPE_SEI;

        case H265E_NALU_SPS:
            return PACK_TYPE_SPS;

        case H265E_NALU_PPS:
            return PACK_TYPE_PPS;

        case H265E_NALU_VPS:
            return PACK_TYPE_VPS;

        default:
            return PACK_TYPE_BUTT;
    }
}
#endif

sint32 mpp_venc_SetFrame(sint32 s32Chn, sint32 s32VencChn, void *mb)
{
    sint32 s32Ret = 0;
    sint32 rchannel;

    if(s32VencChn == STREAM_TYPE_PRI)
    {
        rchannel = s32Chn;
    }
    else if(s32VencChn == STREAM_TYPE_SEC)
    {
        rchannel = m_stVencInfo.u32ChnNum + s32Chn;
    }
    else if(s32VencChn == STREAM_TYPE_SNAP0)
    {
        rchannel = 2*m_stVencInfo.u32ChnNum + s32Chn;
    }

    s32Ret = RK_MPI_SYS_SendMediaBuffer(RK_ID_VENC, rchannel, mb);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_INFO, "RK_MPI_SYS_SendMediaBuffer[%d %d %d] fail\n", s32Chn, s32VencChn, rchannel);
        return s32Ret;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 获取编码码流数据
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
             s32MaxFrmNum --- 本次调用最大允许获取的帧数目
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_GetStream(STREAM_TYPE_E enStreamType, sint32 s32Chn, sint32 s32MaxFrmNum)
{
    sint32 s32Ret = 0, i, j, k;
    uint32 u32LeftSize = 0;
    uint32 u32SrcPhyAddr = 0;
    VENC_CHN VeChnId = 0;
    sint32 s32VencFd = 0;
    VENC_CHN_STATUS_S stStat = {0};
    PACK_TYPE_E enPackType;
    STREAM_FRAME_S stFrame;
    ENCODE_E enEncode = ENCODE_BUTT;
    static SV_BOOL abIsFresh[4] = {0};
    MEDIA_BUFFER szMB = NULL;
    MB_IMAGE_INFO_S stImageInfo = {0};
    static uint32 stframestep[3] = {0};
    struct timeval tv = {0};
    uint64 u64DiffPts = 0ll;
    static uint64 u64PtsLast = 0;
    uint64 u64Interval = 0;

    if (enStreamType > STREAM_TYPE_SNAP1 || s32Chn > VIODE_MAX_CHN)
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            VeChnId = m_stVencInfo.astPriChn[s32Chn].VeChnId;
            s32VencFd = m_stVencInfo.astPriChn[s32Chn].s32VencFd;
            enEncode = m_stVencInfo.enMainEncode;
            break;

        case STREAM_TYPE_SEC:
            VeChnId = m_stVencInfo.astSecChn[s32Chn].VeChnId;
            s32VencFd = m_stVencInfo.astSecChn[s32Chn].s32VencFd;
            enEncode = m_stVencInfo.enSubEncode;
            break;

        case STREAM_TYPE_SNAP0:
            VeChnId = m_stVencInfo.astSnap0Chn[s32Chn].VeChnId;
            s32VencFd = m_stVencInfo.astSnap0Chn[s32Chn].s32VencFd;
            break;

        case STREAM_TYPE_SNAP1:
            VeChnId = m_stVencInfo.astSnap1Chn[s32Chn].VeChnId;
            s32VencFd = m_stVencInfo.astSnap1Chn[s32Chn].s32VencFd;
            break;

        default: return ERR_ILLEGAL_PARAM;
    }

    for (i = 0; i < s32MaxFrmNum; i++)
    {
        s32Ret = RK_MPI_VENC_QueryStatus(VeChnId, &stStat);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_QueryStatus failed! [err=%d]\n", s32Ret);
            return SV_FAILURE;
        }

        if (0 == stStat.u32LeftPackets)
        {
            break;
        }

        szMB = RK_MPI_SYS_GetMediaBuffer(RK_ID_VENC, VeChnId, 30);
        if (!szMB)
        {
            print_level(SV_WARN, "RK_MPI_SYS_GetMediaBuffer get null buffer\n");
            break;
        }

        //s32Ret = RK_MPI_MB_GetImageInfo(szMB, &stImageInfo);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_MB_GetImageInfo failed! [err=%d]\n", s32Ret);
            RK_MPI_MB_ReleaseBuffer(szMB);
            return SV_FAILURE;
        }

        //gettimeofday(&tv, NULL);
        //stFrame.u64PTS = tv.tv_sec*1000000ll + tv.tv_usec;
        mpp_sys_GetDiffPts(&u64DiffPts);
        stFrame.u64PTS = RK_MPI_MB_GetTimestamp(szMB) + u64DiffPts;
		#if 0
        if (enStreamType == STREAM_TYPE_PRI)
        {
            u64Interval = stFrame.u64PTS - u64PtsLast;
            if (u64Interval > 50000)
            {
                print_level(SV_DEBUG, "[VENC] u64PTS: %lld, last: %lld, interval: %lld\n", stFrame.u64PTS, u64PtsLast, stFrame.u64PTS - u64PtsLast);
            }
            u64PtsLast = stFrame.u64PTS;
        }
		#endif
        stFrame.u32Sep = stframestep[enStreamType]++;
        stFrame.u32PackCount = 1;
        switch (RK_MPI_MB_GetFlag(szMB)){
            case VENC_NALU_IDRSLICE:
            case VENC_NALU_ISLICE:
                enPackType = PACK_TYPE_ISLICE;
                break;
            case VENC_NALU_PSLICE:
                enPackType = PACK_TYPE_PSLICE;
                break;
            default:
                enPackType = PACK_TYPE_PSLICE;
                break;
        }

        stFrame.astPacks[0].enPackType = enPackType;
        stFrame.astPacks[0].s32Fd   = RK_MPI_MB_GetFD(szMB);
        stFrame.astPacks[0].pu8Addr = RK_MPI_MB_GetPtr(szMB);
        stFrame.astPacks[0].u32Len = RK_MPI_MB_GetSize(szMB);
        //print_level(SV_ERROR, "Frame:ptr:%p\n", stFrame.astPacks[0].pu8Addr);

        if(NULL != m_stVencInfo.pfDataCallback)
        {
            mpp_sys_CallbackLock();
            m_stVencInfo.pfDataCallback(s32Chn, enStreamType, &stFrame, 0);
            mpp_sys_CallbackUnlock();
        }

        s32Ret = RK_MPI_MB_ReleaseBuffer(szMB);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_ReleaseStream failed! err[%d]\n", s32Ret);

        }
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建H264编码通道
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIChnNum)
             pstVencAttr --- 编码通道属性
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_EXIST - 通道已存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_H264CreateChn(STREAM_TYPE_E enStreamType, sint32 s32Chn, VIDEO_ENCODE_H264_S *pstVencAttr)
{
    sint32 s32Ret = 0;
    sint32 s32VpssGrp = 0;
    VENC_CHN VeChnId = 0;
    sint32 s32VencFd = 0;
    VENC_CHN_ATTR_S stVencChnAttr;
    VENC_H264_CBR_S    stVencH264Cbr;
    VENC_H264_VBR_S    stVencH264Vbr;
    VENC_H264_AVBR_S   stVencH264Avbr;
    VENC_SUPERFRAME_CFG_S stVencSuperFrame;
    RGA_CHN stRgaChn;
    RGA_ATTR_S stRgaAttr;
    VENC_RESOLUTION_PARAM_S stResolution;
    uint32 u32Width, u32Height;


    if (s32Chn < 0 || s32Chn >= m_stVencInfo.u32ChnNum || pstVencAttr->enEncode >= ENCODE_BUTT)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (NULL == pstVencAttr)
    {
        return ERR_NULL_PTR;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = s32Chn;
            break;

        case STREAM_TYPE_SEC:
            if (m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = m_stVencInfo.u32ChnNum + s32Chn;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    stRgaChn = s32Chn * MPP_VPSS_CHN_BUTT + enStreamType;
    s32Ret = RK_MPI_RGA_GetChnAttr(stRgaChn, &stRgaAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    u32Width = stRgaAttr.stImgOut.u32Width;
    u32Height = stRgaAttr.stImgOut.u32Height;
    //print_level(SV_INFO, "VENC[%d] (w,h) (%d, %d)\n", stRgaChn, u32Width, u32Height);

    switch (pstVencAttr->enRcMode)
    {
        case VRC_MODE_VBR:
            if ((pstVencAttr->s32MinQp * pstVencAttr->s32MaxQp < 0) ||
                (pstVencAttr->s32MinQp >= 0 && pstVencAttr->s32MaxQp >= 0 && pstVencAttr->s32MinQp >= pstVencAttr->s32MaxQp))
            {
                print_level(SV_ERROR, "invalid minQp=%d, maxQp=%d\n", pstVencAttr->s32MinQp, pstVencAttr->s32MaxQp);
                return ERR_ILLEGAL_PARAM;
            }
            stVencChnAttr.stRcAttr.enRcMode = pstVencAttr->enEncode == ENCODE_H265 ? VENC_RC_MODE_H265VBR: VENC_RC_MODE_H264VBR;
            stVencH264Vbr.u32Gop = pstVencAttr->u32Gop;
            stVencH264Vbr.u32SrcFrameRateDen     = 1;
            stVencH264Vbr.u32SrcFrameRateNum     = mpp_vi_GetFps(s32Chn);//mpp_venc_Setfps(m_stVencInfo.enVideoMode[s32Chn]);
            stVencH264Vbr.fr32DstFrameRateDen    = 1;
            stVencH264Vbr.fr32DstFrameRateNum    = pstVencAttr->u32TargetFrmRate;
            stVencH264Vbr.u32MaxBitRate     = pstVencAttr->u32Bitrate * 1024;
            if(pstVencAttr->enEncode == ENCODE_H265)
                memcpy(&stVencChnAttr.stRcAttr.stH265Vbr, &stVencH264Vbr, sizeof(VENC_H264_VBR_S));
            else
                memcpy(&stVencChnAttr.stRcAttr.stH264Vbr, &stVencH264Vbr, sizeof(VENC_H264_VBR_S));
            break;

        case VRC_MODE_CBR:
            stVencChnAttr.stRcAttr.enRcMode     = pstVencAttr->enEncode == ENCODE_H265 ? VENC_RC_MODE_H265CBR : VENC_RC_MODE_H264CBR;
            stVencH264Cbr.u32Gop                = pstVencAttr->u32Gop;
            stVencH264Cbr.u32SrcFrameRateDen    = 1;
            stVencH264Cbr.u32SrcFrameRateNum    = mpp_vi_GetFps(s32Chn);//mpp_venc_Setfps(m_stVencInfo.enVideoMode[s32Chn]);
            stVencH264Cbr.fr32DstFrameRateDen   = 1;
            stVencH264Cbr.fr32DstFrameRateNum   = pstVencAttr->u32TargetFrmRate;
            stVencH264Cbr.u32BitRate = pstVencAttr->u32Bitrate * 1024;
            if(pstVencAttr->enEncode == ENCODE_H265)
                memcpy(&stVencChnAttr.stRcAttr.stH265Cbr, &stVencH264Cbr, sizeof(VENC_H264_VBR_S));
            else
                memcpy(&stVencChnAttr.stRcAttr.stH264Cbr, &stVencH264Cbr, sizeof(VENC_H264_VBR_S));
            break;

        case VRC_MODE_ABR:
            stVencChnAttr.stRcAttr.enRcMode = pstVencAttr->enEncode == ENCODE_H265 ? VENC_RC_MODE_H265AVBR : VENC_RC_MODE_H264AVBR;
            stVencH264Avbr.u32Gop            = pstVencAttr->u32Gop;
            stVencH264Avbr.u32SrcFrameRateDen    = 1;
            stVencH264Avbr.u32SrcFrameRateNum    = mpp_vi_GetFps(s32Chn);//mpp_venc_Setfps(m_stVencInfo.enVideoMode[s32Chn]);
            stVencH264Avbr.fr32DstFrameRateDen   = 1;
            stVencH264Avbr.fr32DstFrameRateNum   = pstVencAttr->u32TargetFrmRate;
            stVencH264Avbr.u32MaxBitRate = pstVencAttr->u32Bitrate * 1024;

            if(pstVencAttr->enEncode == ENCODE_H265)
                memcpy(&stVencChnAttr.stRcAttr.stH265Avbr, &stVencH264Avbr, sizeof(VENC_H264_VBR_S));
            else
                memcpy(&stVencChnAttr.stRcAttr.stH264Avbr, &stVencH264Avbr, sizeof(VENC_H264_VBR_S));

            break;

        default : return ERR_ILLEGAL_PARAM;
    }
    stVencChnAttr.stVencAttr.imageType = IMAGE_TYPE_NV12;   //input type
    stVencChnAttr.stVencAttr.enType = pstVencAttr->enEncode == ENCODE_H265 ? RK_CODEC_TYPE_H265 :RK_CODEC_TYPE_H264;
    stVencChnAttr.stVencAttr.u32VirWidth  = u32Width;
    stVencChnAttr.stVencAttr.u32VirHeight = u32Height;
    stVencChnAttr.stVencAttr.u32PicWidth     = u32Width;
    stVencChnAttr.stVencAttr.u32PicHeight    = u32Height;

    stVencChnAttr.stVencAttr.u32Profile = 100;
    stVencChnAttr.stVencAttr.bByFrame        = RK_TRUE;
    //stVencChnAttr.stVencAttr.stAttrH264e.u32Level = 88;
    stVencChnAttr.stGopAttr.enGopMode = VENC_GOPMODE_NORMALP;
    stVencChnAttr.stGopAttr.s32IPQpDelta = 0;

    print_level(SV_INFO, "VENC[%d] (w,h) (%d, %d)\n", VeChnId, stVencChnAttr.stVencAttr.u32VirWidth, stVencChnAttr.stVencAttr.u32VirHeight);
    s32Ret = RK_MPI_VENC_CreateChn(VeChnId, &stVencChnAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_CreateChn failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    stResolution.u32Width       = pstVencAttr->u32PicWidth;
    stResolution.u32Height      = pstVencAttr->u32PicHeight;
    stResolution.u32VirWidth    = pstVencAttr->u32PicWidth;
    stResolution.u32VirHeight   = pstVencAttr->u32PicHeight;
    print_level(SV_INFO, "SetResolution VENC[%d]:(%d, %d)\n", enStreamType, stResolution.u32Width, stResolution.u32Height);
    //s32Ret = RK_MPI_VENC_SetResolution(VeChnId, stResolution);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_SetResolution failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }


    if (m_stVencInfo.bColor2Grey)
    {
        //s32Ret = RK_MPI_VENC_GetVencChnAttr(VeChnId, &stVencChnParam);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_GetVencChnAttr failed! [err=%d]\n", s32Ret);
        }

        //s32Ret = RK_MPI_VENC_SetVencChnAttr(VeChnId, &stVencChnParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetVencChnAttr failed. [err=%d]\n", s32Ret);
        }
    }

    if(pstVencAttr->enRcMode == VRC_MODE_CBR || pstVencAttr->enRcMode == VRC_MODE_ABR)
    {
        s32Ret = RK_MPI_VENC_GetSuperFrameStrategy(VeChnId, &stVencSuperFrame);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_GetSuperFrameStrategy failed. [err=%d]\n", s32Ret);
        }
        //stVencSuperFrame.u32SuperIFrmBitsThr = 1600*1024*8;//800KB 由400KB提高到800KB, RK的处理逻辑有问题
        //stVencSuperFrame.u32SuperPFrmBitsThr = 400*1024*8;//200KB 由100KB提高到200KB, RK的处理逻辑有问题
        //stVencSuperFrame.enSuperFrmMode = SUPERFRM_DISCARD;
        //stVencSuperFrame.enRcPriority = VENC_RC_PRIORITY_BITRATE_FIRST;
        //s32Ret = RK_MPI_VENC_SetSuperFrameStrategy(VeChnId, &stVencSuperFrame);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetSuperFrameStrategy failed. [err=%d]\n", s32Ret);
        }
    }
    print_level(SV_INFO, "mpp_sys_VpssVencBind: %d, %d >>\n", enStreamType, VeChnId);
    if(m_stVencInfo.enVideoMode != VIDEO_MODE_PAL && m_stVencInfo.enVideoMode != VIDEO_MODE_NTSC)
    {
         print_level(SV_INFO, "mpp_sys_VpssVencBind: %d, %d ==\n", enStreamType, VeChnId);
        s32VpssGrp = s32Chn;
        //s32Ret = mpp_sys_VpssVencBind(s32VpssGrp, enStreamType, VeChnId);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_VpssVencBind failed! [err=%d]\n", s32Ret);
            return s32Ret;
        }
    }
    print_level(SV_INFO, "mpp_sys_VpssVencBind: %d, %d <<\n", enStreamType, VeChnId);

    //s32Ret = HI_MPI_VENC_GetStreamBufInfo(VeChnId, &stStreamBufInfo);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_GetStreamBufInfo failed! err[%d]\n", s32Ret);
        return SV_FAILURE;
    }

    s32VencFd = RK_MPI_VENC_GetFd(VeChnId);
    if (STREAM_TYPE_PRI == enStreamType)
    {
        m_stVencInfo.astPriChn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astPriChn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astPriChn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astPriChn[s32Chn].s32VencFd = s32VencFd;
        //m_stVencInfo.astPriChn[s32Chn].stStreamBufInfo = stStreamBufInfo;
    }
    else
    {
        m_stVencInfo.astSecChn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astSecChn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astSecChn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astSecChn[s32Chn].s32VencFd = s32VencFd;
        //m_stVencInfo.astSecChn[s32Chn].stStreamBufInfo = stStreamBufInfo;
    }

    if (m_stVencInfo.s32MaxVencFd < s32VencFd)
    {
        m_stVencInfo.s32MaxVencFd = s32VencFd;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁H264编码通道
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC)
             s32Chn --- 编码通道号 [0, VIChnNum)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 销毁前必需将通道停止编码并对它进行反注册脱离于通道组
 *****************************************************************************/
sint32 mpp_venc_H264DestroyChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{

    sint32 s32Ret = 0;
    sint32 s32VpssGrp = 0;
    VENC_CHN VeChnId = 0;

    if (s32Chn < 0 || s32Chn >= m_stVencInfo.u32ChnNum)
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (!m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_UNEXIST;
            }
            VeChnId = m_stVencInfo.astPriChn[s32Chn].VeChnId;
            break;

        case STREAM_TYPE_SEC:
            if (!m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_UNEXIST;
            }
            VeChnId = m_stVencInfo.astSecChn[s32Chn].VeChnId;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    s32VpssGrp = s32Chn;
    //s32Ret = mpp_sys_VpssVencUnBind(s32VpssGrp, enStreamType, VeChnId);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_sys_VpssVencUnBind VeChnId=%d failed! [err=%d]\n", VeChnId, s32Ret);
        return s32Ret;
    }

    s32Ret = RK_MPI_VENC_DestroyChn(VeChnId);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_DestroyChn VeChnId=%d failed! [err=%d]\n", VeChnId, s32Ret);
        return SV_FAILURE;
    }

    if (STREAM_TYPE_PRI == enStreamType)
    {
        m_stVencInfo.astPriChn[s32Chn].bCreated = SV_FALSE;
    }
    else
    {
        m_stVencInfo.astSecChn[s32Chn].bCreated = SV_FALSE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建MJpeg编码通道
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIChnNum)
             pstVencAttr --- 编码通道属性
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_EXIST - 通道已存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_MJpegCreateChn(STREAM_TYPE_E enStreamType, sint32 s32Chn, VIDEO_ENCODE_H264_S *pstVencAttr)
{
    sint32 s32Ret = 0;
    sint32 s32VpssGrp = 0;
    VENC_CHN VeChnId = 0;
    sint32 s32VencFd = 0;
    VENC_CHN_ATTR_S stVencChnAttr = {0};

    RGA_CHN stRgaChn;
    RGA_ATTR_S stRgaAttr;
    VENC_RESOLUTION_PARAM_S stResolution;
    uint32 u32Width, u32Height;
    sint32 s32Fps;


    if (s32Chn < 0 || s32Chn >= m_stVencInfo.u32ChnNum || pstVencAttr->enEncode >= ENCODE_BUTT)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (NULL == pstVencAttr)
    {
        return ERR_NULL_PTR;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = s32Chn;
            break;

        case STREAM_TYPE_SEC:
            if (m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = m_stVencInfo.u32ChnNum + s32Chn;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    stRgaChn = s32Chn * MPP_VPSS_CHN_BUTT + enStreamType;
    s32Ret = RK_MPI_RGA_GetChnAttr(stRgaChn, &stRgaAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    s32Fps = mpp_vi_GetFps(s32Chn);
    u32Width = stRgaAttr.stImgOut.u32Width;
    u32Height = stRgaAttr.stImgOut.u32Height;
    //print_level(SV_INFO, "VENC[%d] (w,h) (%d, %d)\n", stRgaChn, u32Width, u32Height);
    switch (pstVencAttr->enRcMode)
    {

        case VRC_MODE_VBR:
            stVencChnAttr.stRcAttr.enRcMode =   VENC_RC_MODE_MJPEGCBR;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32SrcFrameRateDen  = 1;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32SrcFrameRateNum  = s32Fps;
            stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateDen = 1;
            stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateNum = pstVencAttr->u32TargetFrmRate;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32BitRate = pstVencAttr->u32Bitrate * 1024;
            break;
        case VRC_MODE_CBR:
        default:
            stVencChnAttr.stRcAttr.enRcMode =   VENC_RC_MODE_MJPEGCBR;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32SrcFrameRateDen  = 1;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32SrcFrameRateNum  = s32Fps;
            stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateDen = 1;
            stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateNum = pstVencAttr->u32TargetFrmRate;
            stVencChnAttr.stRcAttr.stMjpegVbr.u32BitRate = pstVencAttr->u32Bitrate * 1024;
            break;

        //default : return ERR_ILLEGAL_PARAM;
    }
    stVencChnAttr.stVencAttr.imageType = IMAGE_TYPE_NV12;   //input type
    stVencChnAttr.stVencAttr.enType = RK_CODEC_TYPE_MJPEG;
    stVencChnAttr.stVencAttr.u32VirWidth  = u32Width;
    stVencChnAttr.stVencAttr.u32VirHeight = u32Height;
    stVencChnAttr.stVencAttr.u32PicWidth     = u32Width;
    stVencChnAttr.stVencAttr.u32PicHeight    = u32Height;

    stVencChnAttr.stVencAttr.u32Profile = 100;
    stVencChnAttr.stVencAttr.bByFrame        = RK_TRUE;

    stVencChnAttr.stGopAttr.enGopMode = VENC_GOPMODE_NORMALP;
    stVencChnAttr.stGopAttr.s32IPQpDelta = 0;

    print_level(SV_INFO, "VENC[%d] (w,h) (%d, %d)\n", VeChnId, stVencChnAttr.stVencAttr.u32VirWidth, stVencChnAttr.stVencAttr.u32VirHeight);
    s32Ret = RK_MPI_VENC_CreateChn(VeChnId, &stVencChnAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_CreateChn failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }


    s32Ret = RK_MPI_VENC_SetFps(VeChnId, pstVencAttr->u32TargetFrmRate, 1, s32Fps, 1);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_SetFps failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    s32VencFd = RK_MPI_VENC_GetFd(VeChnId);
    if (STREAM_TYPE_PRI == enStreamType)
    {
        m_stVencInfo.astPriChn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astPriChn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astPriChn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astPriChn[s32Chn].s32VencFd = s32VencFd;
    }
    else
    {
        m_stVencInfo.astSecChn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astSecChn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astSecChn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astSecChn[s32Chn].s32VencFd = s32VencFd;
    }

    if (m_stVencInfo.s32MaxVencFd < s32VencFd)
    {
        m_stVencInfo.s32MaxVencFd = s32VencFd;
    }
    return SV_SUCCESS;

}

sint32 mpp_venc_MJpegDestroyChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    return mpp_venc_H264DestroyChn(enStreamType, s32Chn);
}


/******************************************************************************
 * 函数功能: 创建JPEG编码通道
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_SNAP0, STREAM_TYPE_SNAP1)
             s32Chn --- 编码通道号 [0, VIChnNum)
             pstVencAttr --- 编码通道属性
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_MEDIA_NOT_SURPPORT - 操作不支持
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_JpegCreateChn(STREAM_TYPE_E enStreamType, sint32 s32Chn, VIDEO_ENCODE_JPEG_S *pstVencAttr)
{
    sint32 s32Ret = 0, s32Fps;
    sint32 s32VpssGrp = 0;
    VENC_CHN VeChnId = 0;
    sint32 s32VencFd = 0;
    VENC_CHN_ATTR_S stVencChnAttr = {0};
    VENC_ATTR_JPEG_S stVencJpegAttr = {0};
    VENC_JPEG_PARAM_S stVencJpegParam;
    RGA_CHN stRgaChn;
    RGA_ATTR_S stRgaAttr;
    VENC_RESOLUTION_PARAM_S stResolution;
    uint32 u32Width, u32Height;


    if (s32Chn < 0 || s32Chn >= m_stVencInfo.u32ChnNum)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (NULL == pstVencAttr)
    {
        return ERR_NULL_PTR;
    }

    stRgaChn = s32Chn * MPP_VPSS_CHN_BUTT + STREAM_TYPE_SNAP0;
    s32Ret = RK_MPI_RGA_GetChnAttr(stRgaChn, &stRgaAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    u32Width = stRgaAttr.stImgOut.u32Width;
    u32Height = stRgaAttr.stImgOut.u32Height;

    stVencChnAttr.stVencAttr.imageType = IMAGE_TYPE_NV12;
    stVencChnAttr.stVencAttr.enType = RK_CODEC_TYPE_JPEG;
    switch (enStreamType)
    {
        case STREAM_TYPE_SNAP0:
            if (m_stVencInfo.astSnap0Chn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = 2 * m_stVencInfo.u32ChnNum + s32Chn;
            if(m_stVencInfo.enVideoMode != VIDEO_MODE_PAL && m_stVencInfo.enVideoMode != VIDEO_MODE_NTSC)
            {
                stVencChnAttr.stVencAttr.u32VirWidth   = u32Width;
                stVencChnAttr.stVencAttr.u32VirHeight  = u32Height;
                stVencChnAttr.stVencAttr.u32PicWidth      = u32Width;
                stVencChnAttr.stVencAttr.u32PicHeight     = u32Height;

                stVencJpegAttr.u32ZoomWidth = pstVencAttr->u32PicWidth;
                stVencJpegAttr.u32ZoomHeight = pstVencAttr->u32PicHeight;
                stVencJpegAttr.u32ZoomVirWidth = pstVencAttr->u32PicWidth;
                stVencJpegAttr.u32ZoomVirHeight = pstVencAttr->u32PicHeight;
            }
            else
            {
                stVencChnAttr.stVencAttr.u32VirWidth   = u32Width;
                stVencChnAttr.stVencAttr.u32VirHeight  = u32Height;
                stVencChnAttr.stVencAttr.u32PicWidth      = u32Width;
                stVencChnAttr.stVencAttr.u32PicHeight     = u32Height;
                stVencJpegAttr.u32ZoomWidth = 1920;
                stVencJpegAttr.u32ZoomHeight = 1080;
                stVencJpegAttr.u32ZoomVirWidth = 1920;
                stVencJpegAttr.u32ZoomVirHeight = 1080;

            }
            //stVencChnAttr.stVencAttr.u32Profile       = 0;
            stVencChnAttr.stVencAttr.bByFrame         = RK_TRUE;
            break;

        case STREAM_TYPE_SNAP1:
            if (m_stVencInfo.astSnap1Chn[s32Chn].bCreated)
            {
                return ERR_EXIST;
            }
            VeChnId = 3 * m_stVencInfo.u32ChnNum + s32Chn;
            stVencChnAttr.stVencAttr.u32VirWidth   = u32Width;
            stVencChnAttr.stVencAttr.u32VirHeight  = u32Height;
            //stVencChnAttr.stVencAttr.u32Profile       = 0;
            stVencChnAttr.stVencAttr.bByFrame         = RK_TRUE;
            stVencChnAttr.stVencAttr.u32PicWidth      = u32Width;
            stVencChnAttr.stVencAttr.u32PicHeight     = u32Height;
            stVencJpegAttr.u32ZoomWidth         = 704;
            stVencJpegAttr.u32ZoomHeight        = 480;
            stVencJpegAttr.u32ZoomVirWidth      = 704;
            stVencJpegAttr.u32ZoomVirHeight     = 480;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    memcpy(&stVencChnAttr.stVencAttr.stAttrJpege, &stVencJpegAttr, sizeof(VENC_ATTR_JPEG_S));
    print_level(SV_INFO, "VENC[%d] (w,h) (%d, %d)\n", VeChnId, stVencChnAttr.stVencAttr.u32VirWidth, stVencChnAttr.stVencAttr.u32VirHeight);
    s32Ret = RK_MPI_VENC_CreateChn(VeChnId, &stVencChnAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_CreateChn failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    s32Fps = mpp_vi_GetFps(s32Chn);
    s32Ret = RK_MPI_VENC_SetFps(VeChnId, 1, 1, s32Fps, 1);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_SetFps failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    stResolution.u32Width       = pstVencAttr->u32PicWidth;
    stResolution.u32Height      = pstVencAttr->u32PicHeight;
    stResolution.u32VirWidth    = pstVencAttr->u32PicWidth;
    stResolution.u32VirHeight   = pstVencAttr->u32PicHeight;
    //s32Ret = RK_MPI_VENC_SetResolution(VeChnId, stResolution);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_SetResolution failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    if (m_stVencInfo.bColor2Grey)
    {
        //s32Ret = RK_MPI_VENC_GetChnParam(VeChnId, &stVencChnParam);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_GetChnParam failed! [err=%d]\n", s32Ret);
        }

        //stVencChnParam.bColor2Grey = RK_TRUE;
        //s32Ret = HI_MPI_VENC_SetChnParam(VeChnId, &stVencChnParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_SetChnParam failed. [err=%d]\n", s32Ret);
        }
    }

    stVencJpegParam.u32Qfactor = (STREAM_TYPE_SNAP0 == enStreamType) ? pstVencAttr->u32ImgQuality * 20 + 10 : 25;
    stVencJpegParam.u32Qfactor = (stVencJpegParam.u32Qfactor > 99) ? 99 : stVencJpegParam.u32Qfactor;
    s32Ret = RK_MPI_VENC_SetJpegParam(VeChnId, &stVencJpegParam);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_VENC_SetJpegParam failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    if(m_stVencInfo.enVideoMode != VIDEO_MODE_PAL && m_stVencInfo.enVideoMode != VIDEO_MODE_NTSC)
    {
        s32VpssGrp = s32Chn;
        //s32Ret = mpp_sys_VpssVencBind(s32VpssGrp, enStreamType, VeChnId);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_sys_VpssVencBind failed! [err=%d]\n", s32Ret);
            return s32Ret;
        }
    }
#if 0
    s32Ret = HI_MPI_VENC_SetMaxStreamCnt(VeChnId, 1);
    if (s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_SetMaxStreamCnt failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
#endif


    s32VencFd = RK_MPI_VENC_GetFd(VeChnId);
    if (STREAM_TYPE_SNAP0 == enStreamType)
    {
        m_stVencInfo.astSnap0Chn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astSnap0Chn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astSnap0Chn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astSnap0Chn[s32Chn].s32VencFd = s32VencFd;
        //m_stVencInfo.astSnap0Chn[s32Chn].stStreamBufInfo = stStreamBufInfo;
    }
    else
    {
        m_stVencInfo.astSnap1Chn[s32Chn].VeChnId = VeChnId;
        m_stVencInfo.astSnap1Chn[s32Chn].bCreated = SV_TRUE;
        m_stVencInfo.astSnap1Chn[s32Chn].bEnable = SV_FALSE;
        m_stVencInfo.astSnap1Chn[s32Chn].s32VencFd = s32VencFd;
        //m_stVencInfo.astSnap1Chn[s32Chn].stStreamBufInfo = stStreamBufInfo;
    }

    if (m_stVencInfo.s32MaxVencFd < s32VencFd)
    {
        m_stVencInfo.s32MaxVencFd = s32VencFd;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁JPEG编码通道
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_SNAP0, STREAM_TYPE_SNAP1)
             s32Chn --- 编码通道号 [0, VIChnNum)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_JpegDestroyChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    sint32 s32Ret = 0;
    sint32 s32VpssGrp = 0;
    VENC_CHN VeChnId = 0;

    if (s32Chn < 0 || s32Chn >= m_stVencInfo.u32ChnNum)
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_SNAP0:
            VeChnId = m_stVencInfo.astSnap0Chn[s32Chn].VeChnId;
            break;

        case STREAM_TYPE_SNAP1:
            VeChnId = m_stVencInfo.astSnap1Chn[s32Chn].VeChnId;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    s32VpssGrp = s32Chn;
    //s32Ret = mpp_sys_VpssVencUnBind(s32VpssGrp, enStreamType, VeChnId);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_sys_VpssVencUnBind VeChnId=%d failed! [err=%d]\n", VeChnId, s32Ret);
        return s32Ret;
    }

    s32Ret = RK_MPI_VENC_DestroyChn(VeChnId);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_DestroyChn VeChnId=%d failed! [err=%d]\n", VeChnId, s32Ret);
        return SV_FAILURE;
    }

    if (STREAM_TYPE_SNAP0 == enStreamType)
    {
        m_stVencInfo.astSnap0Chn[s32Chn].bCreated = SV_FALSE;
    }
    else
    {
        m_stVencInfo.astSnap1Chn[s32Chn].bCreated = SV_FALSE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 将编码通道注册到编码通道组中
 * 输入参数: VeGroup --- 编码通道组
             enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 注册前必需保证编码通道组和编码通道已创建
 *****************************************************************************/
sint32 mpp_venc_RegisterChn(sint32 VeGroup, STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 将编码通道反注册脱离编码通道组
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 注册前必需保证编码通道组和编码通道已创建
 *****************************************************************************/
sint32 mpp_venc_UnRegisterChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 使能彩色转灰色处理
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Color2GreyEnable()
{
#if 0
    sint32 s32Ret = 0, i;
    VENC_CHN VeChn = 0;
    VENC_CHN_PARAM_S   stVencChnParam;
    SV_BOOL abCreate[3] = {0};

    abCreate[0] = m_stVencInfo.astPriChn[0].bCreated;
    abCreate[1] = m_stVencInfo.astSecChn[0].bCreated;
    abCreate[2] = m_stVencInfo.astSnap0Chn[0].bCreated;
    for (i = 0; i < 3; i++)
    {
        if (!abCreate[i])
        {
            continue;
        }

        VeChn = i;
        s32Ret = HI_MPI_VENC_GetChnParam(VeChn, &stVencChnParam);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_GetChnParam failed! [err=%d]\n", s32Ret);
        }

        stVencChnParam.bColor2Grey = RK_TRUE;
        s32Ret = HI_MPI_VENC_SetChnParam(VeChn, &stVencChnParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_SetChnParam failed. [err=%d]\n", s32Ret);
        }
    }

    for (i = 0; i < 2; i++)
    {
        if (!abCreate[i])
        {
            continue;
        }

        VeChn = i;
        s32Ret = HI_MPI_VENC_RequestIDR(VeChn, HI_FALSE);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_RequestIDR failed. [err=%d]\n", s32Ret);
        }
    }

    m_stVencInfo.bColor2Grey = SV_TRUE;
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 禁止彩色转灰色处理
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_Color2GreyDisable()
{
#if 0
    sint32 s32Ret = 0, i;
    VENC_CHN VeChn = 0;
    VENC_CHN_PARAM_S   stVencChnParam;
    SV_BOOL abCreate[3] = {0};

    abCreate[0] = m_stVencInfo.astPriChn[0].bCreated;
    abCreate[1] = m_stVencInfo.astSecChn[0].bCreated;
    abCreate[2] = m_stVencInfo.astSnap0Chn[0].bCreated;

    for (i = 0; i < 3; i++)
    {
        if (!abCreate[i])
        {
            continue;
        }

        VeChn = i;
        s32Ret = HI_MPI_VENC_GetChnParam(VeChn, &stVencChnParam);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_GetChnParam failed! [err=%d]\n", s32Ret);
        }

        stVencChnParam.bColor2Grey = HI_FALSE;
        s32Ret = HI_MPI_VENC_SetChnParam(VeChn, &stVencChnParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_SetChnParam failed. [err=%d]\n", s32Ret);
        }
    }

    m_stVencInfo.bColor2Grey = SV_FALSE;
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 请求立即生成一个H264关键帧
 * 输入参数: s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
             enStreamType --- 码流类型 [STREAM_TYPE_PRI, STREAM_TYPE_SEC]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_RequestIFrame(sint32 s32Chn, STREAM_TYPE_E enStreamType)
{
    sint32 s32Ret = 0, i;
    VENC_CHN VeChn = 0;

    if (s32Chn >= VIODE_MAX_CHN || STREAM_TYPE_PRI != enStreamType || STREAM_TYPE_SEC != enStreamType)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (STREAM_TYPE_PRI == enStreamType && !m_stVencInfo.astPriChn[s32Chn].bCreated
        || STREAM_TYPE_SEC == enStreamType && !m_stVencInfo.astSecChn[s32Chn].bCreated)
    {
        return ERR_UNEXIST;
    }

    VeChn = (STREAM_TYPE_PRI == enStreamType) ? m_stVencInfo.astPriChn[s32Chn].VeChnId : \
                                                m_stVencInfo.astSecChn[s32Chn].VeChnId;
    s32Ret = RK_MPI_VENC_RequestIDR(VeChn, RK_FALSE);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_RequestIDR failed. [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 使能某编码通道进行编码
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_EnableChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    sint32 s32Ret = 0;
    VENC_RECV_PIC_PARAM_S stRecvParam = {-1};

    if (enStreamType > STREAM_TYPE_SNAP1 || s32Chn >= VIODE_MAX_CHN)
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (!m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = RK_MPI_VENC_StartRecvFrame(m_stVencInfo.astPriChn[s32Chn].VeChnId, &stRecvParam);
            m_stVencInfo.astPriChn[s32Chn].bEnable = (SV_SUCCESS == s32Ret ? SV_TRUE : SV_FALSE);
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SEC:
            if (!m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = RK_MPI_VENC_StartRecvFrame(m_stVencInfo.astSecChn[s32Chn].VeChnId, &stRecvParam);
            m_stVencInfo.astSecChn[s32Chn].bEnable = (SV_SUCCESS == s32Ret ? SV_TRUE : SV_FALSE);
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SNAP0:
            if (!m_stVencInfo.astSnap0Chn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = RK_MPI_VENC_StartRecvFrame(m_stVencInfo.astSnap0Chn[s32Chn].VeChnId, &stRecvParam);
            m_stVencInfo.astSnap0Chn[s32Chn].bEnable = (SV_SUCCESS == s32Ret ? SV_TRUE : SV_FALSE);
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SNAP1:
            if (!m_stVencInfo.astSnap1Chn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = RK_MPI_VENC_StartRecvFrame(m_stVencInfo.astSnap1Chn[s32Chn].VeChnId, &stRecvParam);
            m_stVencInfo.astSnap1Chn[s32Chn].bEnable = (SV_SUCCESS == s32Ret ? SV_TRUE : SV_FALSE);
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        default:
            return ERR_ILLEGAL_PARAM;
    }

    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_StartRecvPic failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 禁止某编码通道编码
 * 输入参数: enStreamType --- 编码通道码流类型 (STREAM_TYPE_PRI, STREAM_TYPE_SEC, STREAM_TYPE_SNAP0)
             s32Chn --- 编码通道号 [0, VIODE_MAX_CHN)
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_INVALID_CHNID - 通道号无效
             ERR_UNEXIST - 通道不存在
             ERR_NOT_PERM - 操作不允许
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_DisableChn(STREAM_TYPE_E enStreamType, sint32 s32Chn)
{
    sint32 s32Ret = 0;

    if (enStreamType > STREAM_TYPE_SNAP1 || s32Chn > VIODE_MAX_CHN)
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = HI_MPI_VENC_StopRecvFrame(m_stVencInfo.astPriChn[s32Chn].VeChnId);
            m_stVencInfo.astPriChn[s32Chn].bEnable = SV_FALSE;
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SEC:
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = HI_MPI_VENC_StopRecvFrame(m_stVencInfo.astSecChn[s32Chn].VeChnId);
            m_stVencInfo.astSecChn[s32Chn].bEnable = SV_FALSE;
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SNAP0:
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = HI_MPI_VENC_StopRecvFrame(m_stVencInfo.astSnap0Chn[s32Chn].VeChnId);
            m_stVencInfo.astSnap0Chn[s32Chn].bEnable = SV_FALSE;
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        case STREAM_TYPE_SNAP1:
            pthread_mutex_lock(&m_stVencInfo.mutexLock);
            //s32Ret = RK_MPI_VENC_StartRecvFrame(m_stVencInfo.astSnap1Chn[s32Chn].VeChnId);
            m_stVencInfo.astSnap1Chn[s32Chn].bEnable = SV_FALSE;
            pthread_mutex_unlock(&m_stVencInfo.mutexLock);
            break;

        default: return ERR_ILLEGAL_PARAM;
    }

    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_StopRecvFrame failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 开启某路通道的快速抓拍功能
 * 输入参数: s32ChnMask --- 通道掩码
             u32Quality ---- 图片质量级别 [0-5]: 数值超高质量越好
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 可根据掩码开启多路通道
 *****************************************************************************/
sint32 mpp_venc_FastSnapStart(sint32 s32ChnMask, uint32 u32Quality)
{
    sint32 s32Ret = 0, i , s32Fps;
    VENC_CHN VeChnId = 0;
    VENC_JPEG_PARAM_S stVencJpegParam;

    if (s32ChnMask != 0x1 || u32Quality > 5)
    {
        return ERR_ILLEGAL_PARAM;
    }
    mpp_venc_FastSnapStop();
    pthread_mutex_lock(&m_stVencInfo.mutexLock);
    for (i = 0; i < m_stVencInfo.u32ChnNum; i++)
    {

        if(! m_stVencInfo.astSnap0Chn[i].bCreated)
			continue;
        VeChnId = m_stVencInfo.astSnap0Chn[i].VeChnId;
        s32Fps = mpp_vi_GetFps(i);
        //s32Fps = mpp_venc_Setfps(m_stVencInfo.enVideoMode[i]);

        s32Ret = RK_MPI_VENC_SetFps(VeChnId, s32Fps, 1, s32Fps, 1);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetFps failed! [err=%d]\n", s32Ret);
        }
        //s32Ret = RK_MPI_VENC_GetJpegParam(VeChnId, &stVencJpegParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_GetJpegParam failed! [ch%d, err=%d]\n", i, s32Ret);
        }

        stVencJpegParam.u32Qfactor = u32Quality * 20 + 10;
        stVencJpegParam.u32Qfactor = (stVencJpegParam.u32Qfactor > 99) ? 99 : stVencJpegParam.u32Qfactor;
        s32Ret = RK_MPI_VENC_SetJpegParam(VeChnId, &stVencJpegParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetJpegParam failed! [ch%d, err=%d]\n", i, s32Ret);
        }
    }

    pthread_mutex_unlock(&m_stVencInfo.mutexLock);
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 关闭快速抓拍功能
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_venc_FastSnapStop()
{
    sint32 s32Ret = 0, i, s32Fps;
    uint32 u32Quality = 3;
    VENC_CHN VeChnId = 0;
    VENC_JPEG_PARAM_S stVencJpegParam;

    pthread_mutex_lock(&m_stVencInfo.mutexLock);
    for (i = 0; i < m_stVencInfo.u32ChnNum; i++)
    {
        if(! m_stVencInfo.astSnap0Chn[i].bCreated)
			continue;
        VeChnId = m_stVencInfo.astSnap0Chn[i].VeChnId;
        s32Fps = mpp_vi_GetFps(i);
        //s32Fps = mpp_venc_Setfps(m_stVencInfo.enVideoMode[i]);
        s32Ret = RK_MPI_VENC_SetFps(VeChnId, 1, 1, s32Fps, 1);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetFps failed! [err=%d]\n", s32Ret);
        }

        //s32Ret = RK_MPI_VENC_GetJpegParam(VeChnId, &stVencJpegParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_GetJpegParam failed! [ch%d, err=%d]\n", i, s32Ret);
        }

        stVencJpegParam.u32Qfactor = u32Quality * 20 + 10;
        stVencJpegParam.u32Qfactor = (stVencJpegParam.u32Qfactor > 99) ? 99 : stVencJpegParam.u32Qfactor;
        s32Ret = RK_MPI_VENC_SetJpegParam(VeChnId, &stVencJpegParam);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VENC_SetJpegParam failed! [ch%d, err=%d]\n", i, s32Ret);
        }

    }
    pthread_mutex_unlock(&m_stVencInfo.mutexLock);
    return SV_SUCCESS;
}

sint32 mpp_venc_H264AttrSet(STREAM_TYPE_E enStreamType, sint32 s32Chn, VIDEO_ENCODE_H264_S *pstVencAttr)
{
#if 0
    sint32 s32Ret = 0;
    VENC_CHN VeChnId = 0;
    VENC_CHN_ATTR_S stVencAttr;
    VENC_SUPERFRAME_CFG_S stVencSuperFrame;

    if (s32Chn < 0 || s32Chn >= VENC_MAX_CHN_NUM)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (NULL == pstVencAttr)
    {
        return ERR_NULL_PTR;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (!m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            VeChnId = m_stVencInfo.astPriChn[s32Chn].VeChnId;
            break;

        case STREAM_TYPE_SEC:
            if (!m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            VeChnId = m_stVencInfo.astSecChn[s32Chn].VeChnId;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    s32Ret = RK_MPI_VENC_GetVencChnAttr(VeChnId, &stVencAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_GetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    stVencAttr.stVencAttr.enType = PT_H264;
    stVencAttr.stVencAttr.u32MaxPicWidth  = pstVencAttr->u32PicWidth;
    stVencAttr.stVencAttr.u32MaxPicHeight = pstVencAttr->u32PicHeight;
    stVencAttr.stVencAttr.u32BufSize      = pstVencAttr->u32PicWidth * pstVencAttr->u32PicHeight * 2;

    stVencAttr.stVencAttr.u32Profile      = 0;
    stVencAttr.stVencAttr.bByFrame        = RK_TRUE;
    stVencAttr.stVencAttr.u32PicWidth     = pstVencAttr->u32PicWidth;
    stVencAttr.stVencAttr.u32PicHeight    = pstVencAttr->u32PicHeight;
    switch (pstVencAttr->enRcMode)
    {
        case VRC_MODE_VBR:
            stVencAttr.stRcAttr.enRcMode                    = VENC_RC_MODE_H264VBR;
            stVencAttr.stRcAttr.stH264Vbr.u32Gop            = pstVencAttr->u32Gop;
            stVencAttr.stRcAttr.stH264Vbr.u32StatTime       = 1;
            stVencAttr.stRcAttr.stH264Vbr.u32SrcFrameRate   = pstVencAttr->u32ViFrmRate;
            stVencAttr.stRcAttr.stH264Vbr.fr32DstFrameRate  = pstVencAttr->u32TargetFrmRate;
            stVencAttr.stRcAttr.stH264Vbr.u32MaxBitRate     = pstVencAttr->u32Bitrate;
            break;

        case VRC_MODE_CBR:
            stVencAttr.stRcAttr.enRcMode                    = VENC_RC_MODE_H264CBR;
            stVencAttr.stRcAttr.stH264Cbr.u32Gop            = pstVencAttr->u32Gop;
            stVencAttr.stRcAttr.stH264Cbr.u32StatTime       = 1;
            stVencAttr.stRcAttr.stH264Cbr.u32SrcFrameRate   = pstVencAttr->u32ViFrmRate;
            stVencAttr.stRcAttr.stH264Cbr.fr32DstFrameRate  = pstVencAttr->u32TargetFrmRate;
            stVencAttr.stRcAttr.stH264Cbr.u32BitRate        = pstVencAttr->u32Bitrate;
            break;

        case VRC_MODE_ABR:
            stVencAttr.stRcAttr.enRcMode                    = VENC_RC_MODE_H264AVBR;
            stVencAttr.stRcAttr.stH264AVbr.u32Gop           = pstVencAttr->u32Gop;
            stVencAttr.stRcAttr.stH264AVbr.u32StatTime      = 1;
            stVencAttr.stRcAttr.stH264AVbr.u32SrcFrameRate  = pstVencAttr->u32ViFrmRate;
            stVencAttr.stRcAttr.stH264AVbr.fr32DstFrameRate = pstVencAttr->u32TargetFrmRate;
            stVencAttr.stRcAttr.stH264AVbr.u32MaxBitRate    = pstVencAttr->u32Bitrate;
            break;

        case VRC_MODE_FIXQP:
            stVencAttr.stRcAttr.enRcMode                    = VENC_RC_MODE_H264FIXQP;
            stVencAttr.stRcAttr.stH264FixQp.u32Gop          = pstVencAttr->u32Gop;
            stVencAttr.stRcAttr.stH264FixQp.u32SrcFrameRate = pstVencAttr->u32ViFrmRate;
            stVencAttr.stRcAttr.stH264FixQp.fr32DstFrameRate= pstVencAttr->u32TargetFrmRate;
            stVencAttr.stRcAttr.stH264FixQp.u32IQp          = (pstVencAttr->s32IQp < 0) ? 20 : pstVencAttr->s32IQp;
            stVencAttr.stRcAttr.stH264FixQp.u32PQp          = (pstVencAttr->s32PQp < 0) ? 23 : pstVencAttr->s32PQp;
            stVencAttr.stRcAttr.stH264FixQp.u32BQp          = (pstVencAttr->s32PQp < 0) ? 23 : pstVencAttr->s32PQp;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    s32Ret = HI_MPI_VENC_SetChnAttr(VeChnId, &stVencAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_SetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    if(pstVencAttr->enRcMode == VRC_MODE_CBR || pstVencAttr->enRcMode == VRC_MODE_ABR)
    {
        s32Ret = HI_MPI_VENC_GetSuperFrameStrategy(VeChnId, &stVencSuperFrame);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_GetSuperFrameStrategy failed. [err=%d]\n", s32Ret);
        }

        stVencSuperFrame.u32SuperIFrmBitsThr = 400*1024*8;//400KB
        stVencSuperFrame.u32SuperPFrmBitsThr = 100*1024*8;//100KB
        stVencSuperFrame.enSuperFrmMode = SUPERFRM_DISCARD;
        stVencSuperFrame.enRcPriority = VENC_RC_PRIORITY_BITRATE_FIRST;
        s32Ret = HI_MPI_VENC_SetSuperFrameStrategy(VeChnId, &stVencSuperFrame);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VENC_SetSuperFrameStrategy failed. [err=%d]\n", s32Ret);
        }
    }
#endif
    return SV_SUCCESS;
}

sint32 mpp_venc_H264AttrGet(STREAM_TYPE_E enStreamType, sint32 s32Chn, VIDEO_ENCODE_H264_S *pstVencAttr)
{
#if 0
    sint32 s32Ret = 0;
    VENC_CHN VeChnId = 0;
    VENC_CHN_ATTR_S stVencAttr;

    if (s32Chn < 0 || s32Chn >= VENC_MAX_CHN_NUM)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (NULL == pstVencAttr)
    {
        return ERR_NULL_PTR;
    }

    switch (enStreamType)
    {
        case STREAM_TYPE_PRI:
            if (!m_stVencInfo.astPriChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            VeChnId = m_stVencInfo.astPriChn[s32Chn].VeChnId;
            break;

        case STREAM_TYPE_SEC:
            if (!m_stVencInfo.astSecChn[s32Chn].bCreated)
            {
                return ERR_INVALID_CHNID;
            }
            VeChnId = m_stVencInfo.astSecChn[s32Chn].VeChnId;
            break;

        default : return ERR_ILLEGAL_PARAM;
    }

    s32Ret = HI_MPI_VENC_GetChnAttr(VeChnId, &stVencAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VENC_GetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    pstVencAttr->u32PicWidth = stVencAttr.stVencAttr.u32PicWidth;
    pstVencAttr->u32PicHeight = stVencAttr.stVencAttr.u32PicHeight;
    pstVencAttr->bMainStream = STREAM_TYPE_PRI == enStreamType ? SV_TRUE : SV_FALSE;;
    pstVencAttr->bByFrame = stVencAttr.stVencAttr.bByFrame;
    pstVencAttr->u32Bitrate = 2000;
    pstVencAttr->s32MinQp = 10;
    pstVencAttr->s32MaxQp = 40;
    pstVencAttr->s32IQp = 20;
    pstVencAttr->s32PQp = 23;
    switch (stVencAttr.stRcAttr.enRcMode)
    {
        case VENC_RC_MODE_H264CBR:
            pstVencAttr->enRcMode = VRC_MODE_CBR;
            pstVencAttr->u32ViFrmRate = stVencAttr.stRcAttr.stH264Cbr.u32SrcFrameRate;
            pstVencAttr->u32TargetFrmRate = stVencAttr.stRcAttr.stH264Cbr.fr32DstFrameRate;
            pstVencAttr->u32Gop = stVencAttr.stRcAttr.stH264Cbr.u32Gop;
            pstVencAttr->u32Bitrate = stVencAttr.stRcAttr.stH264Cbr.u32BitRate;
            break;

        case VENC_RC_MODE_H264VBR:
            pstVencAttr->enRcMode = VRC_MODE_VBR;
            pstVencAttr->u32ViFrmRate = stVencAttr.stRcAttr.stH264Vbr.u32SrcFrameRate;
            pstVencAttr->u32TargetFrmRate = stVencAttr.stRcAttr.stH264Vbr.fr32DstFrameRate;
            pstVencAttr->u32Gop = stVencAttr.stRcAttr.stH264Vbr.u32Gop;
            pstVencAttr->u32Bitrate = stVencAttr.stRcAttr.stH264Vbr.u32MaxBitRate;
            break;

        case VENC_RC_MODE_H264AVBR:
            pstVencAttr->enRcMode = VRC_MODE_ABR;
            pstVencAttr->u32ViFrmRate = stVencAttr.stRcAttr.stH264AVbr.u32SrcFrameRate;
            pstVencAttr->u32TargetFrmRate = stVencAttr.stRcAttr.stH264AVbr.fr32DstFrameRate;
            pstVencAttr->u32Gop = stVencAttr.stRcAttr.stH264AVbr.u32Gop;
            pstVencAttr->u32Bitrate = stVencAttr.stRcAttr.stH264AVbr.u32MaxBitRate;
            break;

        case VENC_RC_MODE_H264FIXQP:
            pstVencAttr->enRcMode = VRC_MODE_FIXQP;
            pstVencAttr->u32ViFrmRate = stVencAttr.stRcAttr.stH264FixQp.u32SrcFrameRate;
            pstVencAttr->u32TargetFrmRate = stVencAttr.stRcAttr.stH264FixQp.fr32DstFrameRate;
            pstVencAttr->u32Gop = stVencAttr.stRcAttr.stH264FixQp.u32Gop;
            pstVencAttr->s32IQp = stVencAttr.stRcAttr.stH264FixQp.u32IQp;
            pstVencAttr->s32PQp = stVencAttr.stRcAttr.stH264FixQp.u32PQp;
            break;
    }
#endif
    return SV_SUCCESS;
}

sint32 mpp_venc_RenewJpegSize(VIDEO_MODE_EE newVideoMode, uint32 u32NewW, uint32 u32NewH)
{
    sint32 s32Ret = 0, s32Chn = 0;
    VIDEO_ENCODE_JPEG_S stJpegVencAttr;
    stJpegVencAttr.u32Priority = 0;
    stJpegVencAttr.u32ImgQuality = 3;
    stJpegVencAttr.u32PicWidth = u32NewW;
    stJpegVencAttr.u32PicHeight = u32NewH;

    s32Ret = mpp_venc_DisableChn(STREAM_TYPE_SNAP0, s32Chn);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_venc_EnableChn snap ch%d failed. [err=%d]\n", s32Chn, s32Ret);
        return SV_FAILURE;
    }

    s32Ret = mpp_venc_JpegDestroyChn(STREAM_TYPE_SNAP0, s32Chn);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_venc_JpegDestroyChn Snap0Chn=%d failed! [err=%d]\n", s32Chn, s32Ret);
        return SV_FAILURE;
    }

    s32Ret = mpp_venc_JpegCreateChn(STREAM_TYPE_SNAP0, s32Chn, &stJpegVencAttr);
    if (SV_SUCCESS != s32Ret)
    {
       print_level(SV_ERROR, "mpp_venc_JpegCreateChn Sanp0Chn=%d failed! [err=%d]\n", s32Chn, s32Ret);
       return SV_FAILURE;
    }

   s32Ret = mpp_venc_EnableChn(STREAM_TYPE_SNAP0, s32Chn);
    if (SV_SUCCESS != s32Ret)
    {
       print_level(SV_ERROR, "mpp_venc_EnableChn snap ch%d failed. [err=%d]\n", s32Chn, s32Ret);
       return SV_FAILURE;
    }
    return SV_SUCCESS;
}

sint32 mpp_venc_RenewAttr(VIDEO_MODE_EE *pnewVideoMode)
{
    sint32 s32Ret, i;
    sint32 s32InFps, s32OutFps;
    sint32 VeChnId;
    VENC_CHN_ATTR_S stVencChnAttr;
    for(i = 0; i < m_stVencInfo.u32ChnNum; i++)
    {
        if(m_stVencInfo.enVideoMode[i] == pnewVideoMode[i])
        {
            continue;
        }

        m_stVencInfo.enVideoMode[i] = pnewVideoMode[i];
        s32InFps = mpp_vi_GetFps(i);
        //s32InFps = mpp_venc_Setfps(m_stVencInfo.enVideoMode[i]);
        if(m_stVencInfo.astPriChn[i].bCreated)
        {
            VeChnId = m_stVencInfo.astPriChn[i].VeChnId;
            s32Ret = RK_MPI_VENC_GetVencChnAttr(VeChnId, &stVencChnAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_VENC_GetVencChnAttr fail! [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
            switch (stVencChnAttr.stRcAttr.enRcMode)
            {
                case VENC_RC_MODE_H264VBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Vbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_H264CBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_H264AVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Avbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_MJPEGVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_MJPEGCBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stMjpegCbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_H265VBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Vbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_H265CBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Cbr.fr32DstFrameRateNum;
                    break;
                case VENC_RC_MODE_H265AVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Avbr.fr32DstFrameRateNum;
                    break;
                default:
                    s32OutFps = 25;
                    break;
            }
            s32Ret = RK_MPI_VENC_SetFps(VeChnId, s32OutFps, 1, s32InFps, 1);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_VENC_SetFps fail! [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
        }

        if(m_stVencInfo.astSecChn[i].bCreated)
        {
            VeChnId = m_stVencInfo.astSecChn[i].VeChnId;
            s32Ret = RK_MPI_VENC_GetVencChnAttr(VeChnId, &stVencChnAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_VENC_GetVencChnAttr fail! [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
            switch (stVencChnAttr.stRcAttr.enRcMode)
            {
                case VENC_RC_MODE_H264VBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Vbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_H264CBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Cbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_H264AVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH264Avbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_MJPEGVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stMjpegVbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_MJPEGCBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stMjpegCbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_H265VBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Vbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_H265CBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Cbr.fr32DstFrameRateDen;
                    break;
                case VENC_RC_MODE_H265AVBR:
                    s32OutFps = stVencChnAttr.stRcAttr.stH265Avbr.fr32DstFrameRateDen;
                    break;
                default:
                    s32OutFps = 25;
                    break;
            }

            s32Ret = RK_MPI_VENC_SetFps(VeChnId, s32OutFps, 1, s32InFps, 1);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_VENC_SetFps fail! [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
        }

        if(m_stVencInfo.astSnap0Chn[i].bCreated)
        {
            VeChnId = m_stVencInfo.astSnap0Chn[i].VeChnId;
            s32Ret = RK_MPI_VENC_SetFps(VeChnId, 1, 1, s32InFps, 1);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_VENC_SetFps fail! [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
        }
    }


    return SV_SUCCESS;
}


void mpp_venc_UpdateVedioMode(VIDEO_MODE_EE newVideoMode)
{
    m_stVencInfo.enVideoMode[0] = newVideoMode;//This statment must be updated each time and before MEDIA_VENC_H264ChnRecreate
}


sint32 mpp_venc_SetGop(sint32 s32Chn,uint32 u32Gop)
{
	sint32 s32Ret;
	s32Ret = RK_MPI_VENC_SetGop(s32Chn, u32Gop);

	return s32Ret;
}


