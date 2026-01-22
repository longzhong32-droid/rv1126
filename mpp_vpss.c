/******************************************************************************
Copyright (C) 2017-2019 广州敏视数码科技有限公司版权所有.

文件名：mpp_vpss.c

作者: 许家铭    版本: v1.0.0(初始版本号)   日期: 2021-04-26

文件功能描述: 封装RK MPP视频处理子系统模块功能

其他:

版本: v1.0.0(最新版本号)

历史记录: // 修改历史记录列表,每条记录应包括修改日期,作者及修改内容简述


*******************************************************************************/
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <error.h>
#include <sys/prctl.h>
#include <pthread.h>
#include <errno.h>

#include "print.h"
#include "common.h"
#include "../../../include/board.h"
#include "rkmedia_api.h"
#include "mpp_com.h"
#include "mpp_vpss.h"
#include "media.h"
#include "mpp_vosd.h"
#include "media_sem.h"
#include "media_shm.h"

#define PD_ALG_WIDTH        608                     /* 算法图像帧宽度 */
#define PD_ALG_HEIGHT       352                     /* 算法图像帧高度 */
#define PD_ALG_WIDTH_90     288                     /* 算法图像帧宽度，旋转90° */
#define PD_ALG_HEIGHT_90    480                     /* 算法图像帧高度，旋转90° */

#define R151_ALG_WIDTH      608                     /* R151摄像头算法图像帧宽度 */
#define R151_ALG_HEIGHT     352                     /* R151摄像头算法图像帧高度 */
#define R151_ALG_WIDTH_90   384                     /* R151摄像头算法图像帧宽度，旋转90° */
#define R151_ALG_HEIGHT_90  704                     /* R151摄像头算法图像帧高度，旋转90° */

#define max(x, y) ((x) > (y) ? (x) : (y))
#define min(x, y) ((x) < (y) ? (x) : (y))


#if((BOARD == BOARD_ADA47V1) || (BOARD == BOARD_ADA900V1))
#define MPP_VPSS_TMP_FORMAT IMAGE_TYPE_RGB565

#else
#define MPP_VPSS_TMP_FORMAT IMAGE_TYPE_NV12
#endif

#define MPP_VPSS_TOTAL_CHN (MPP_VPSS_CHN_BUTT*MEDIA_MAX_CHN)

#define printf_RgaAttr(stRgaAttr) \
{ \
    print_level(SV_INFO, "u16Rotaion:%d bEnBufPool:%d u16BufPoolCnt:%d enFlip:%d \n"  \
                         "In==> imgType:%d u32X:%d u32Y:%d u32Width:%d u32Height:%d u32HorStride:%d u32VirStride:%d \n"  \
                         "OUt=> imgType:%d u32X:%d u32Y:%d u32Width:%d u32Height:%d u32HorStride:%d u32VirStride:%d \n",  \
                         stRgaAttr.u16Rotaion, stRgaAttr.bEnBufPool, stRgaAttr.u16BufPoolCnt,stRgaAttr.enFlip,  \
                         stRgaAttr.stImgIn.imgType,stRgaAttr.stImgIn.u32X,stRgaAttr.stImgIn.u32Y,stRgaAttr.stImgIn.u32Width,stRgaAttr.stImgIn.u32Height,stRgaAttr.stImgIn.u32HorStride,stRgaAttr.stImgIn.u32VirStride,  \
                         stRgaAttr.stImgOut.imgType,stRgaAttr.stImgOut.u32X,stRgaAttr.stImgOut.u32Y,stRgaAttr.stImgOut.u32Width,stRgaAttr.stImgOut.u32Height,stRgaAttr.stImgOut.u32HorStride,stRgaAttr.stImgOut.u32VirStride \
                         ); \
}

#define MPP_VPSS_ALG_BUF_NUM    ALG_MULTI_BUF_NUM

#define         MPP_RETURN(x)   {if (x == MPP_VPSS_CHN_JPEG) return 0;}
#define         MPP_CONTINUE(x)  {if (x == MPP_VPSS_CHN_JPEG) continue;}

#ifndef         MPP_ALIGN(x, a)
#define         MPP_ALIGN(x, a)  (((x)+(a)-1)&~((a)-1))
#endif

/*************************************************************
 * 通道 0 为 主码流绑定VENC H264 通道
 * 通道 1 为 子码流绑定VENC H264 通道
 * 通道 2 为 jpeg流绑定VENC mjpeg 通道
 * 通道 3 为 VO输出通道
 * 通道 4 为 算法接口
 *************************************************************/

/* 算法通道信息 */
typedef struct tagVpssAlgInfo_S
{
    SV_BOOL bInit[VIM_MAX_DEV_NUM];
    uint32  u32FD[VIM_MAX_DEV_NUM][MPP_VPSS_ALG_BUF_NUM];
    uint64  u64Pts[VIM_MAX_DEV_NUM][MPP_VPSS_ALG_BUF_NUM];
    uint32  u32Width;
    uint32  u32Height;
} MPP_VPSS_ALG_INFO_S;

/* 视频处理模块控制信息 */
typedef struct tagVpssInfo_S
{
    uint32              u32ChnNum;                          /* 视频源通道数目 */
    SEN_TYPE_E          enSenChipType;                      /* 前端sensor芯片类型 */
    VIDEO_MODE_EE       enVideoMode[MEDIA_MAX_CHN];         /* 视频制式 */
    CHN_ALG_E           enAlgType[MEDIA_MAX_CHN];           /* 算法类型 */
    RGA_FLIP_E          enFlip;                             /* 画面水平垂直翻转模式 */
    SV_ROT_ANGLE_E      enRotateAngle;                      /* 画面旋转角度 */
    SV_SIZE_S           u32Sizes[MPP_VPSS_MAX_CHN_NUM];     /* 不同通道的尺寸 */ //对于RK版本的venc,不支持设置尺寸,所以应该在VPSS先设置
    uint32              u32Tid[MPP_VPSS_TOTAL_CHN];         /* 线程id */
    uint32              u32MainTid[VIM_MAX_DEV_NUM];        /* 主码流线程id */
    uint32              u32SecTid[VIM_MAX_DEV_NUM];         /* 子码流线程id */
    uint32              u32JpegTid[VIM_MAX_DEV_NUM];        /* jpeg流线程id */
    uint32              u32AlgTid[VIM_MAX_DEV_NUM];         /* 算法流线程id */
    SV_BOOL             bRunning;                           /* 线程运行标志位 */
    SV_BOOL             bInterrupt[MPP_VPSS_TOTAL_CHN];     /* 是否暂停获取通道数据 */
    SV_BOOL             bPictureStream;                     /* 是否需要图片流 */
    SV_BOOL             bAlgSingalFrame;                    /* 算法是否使用单帧模式（开启多帧缓存时） */
    NETWORK_STAT_S      stNetworkStat[NETWORK_TYPE_BUTT];   /* 网络状态，决定是否要进行网络流的osd叠加 */
    MEDIA_YUV_CALLBACK  pfYuvCallback;                      /* YUV数据回调函数指针 */
    MEDIA_RGB_CALLBACK  pfRGBCallback;                      /* RGB数据回调函数指针 */
    MEDIA_BUF_CALLBACK  pfBufCallback;                      /* BUF数据回调函数指针 */

    MPP_VPSS_ALG_INFO_S stVpssAlgInfo;
} MPP_VPSS_INFO_S;

MPP_VPSS_INFO_S m_stVpssInfo = {0};     /* 视频处理模块控制信息 */

typedef struct tagVpss_DUMP_MEMBUF_S
{
    SV_BOOL bCreated;
    //VB_BLK  hBlock;
    //VB_POOL hPool;
    uint64  u64PhyAddr;
    uint64  u64VirAddr;
    uint32  u32MemSize;
} MPP_VPSS_DUMP_MEMBUF_S;

typedef struct tagVpss_DEI_S
{
    SV_BOOL   bRunning;                 /* 线程是否正在运行 */
    SV_SIZE_S stPriVencSize;            /* 主码流编码画面大小 (宽高) */
    uint32    u32DEITid;                /* DEI线程ID */
}MPP_VPSS_DEI_S;

static MPP_VPSS_DUMP_MEMBUF_S stVpssMem[3] = {0};
static MPP_VPSS_DEI_S stVpssDEI = {0};
static MEDIA_BUFFER stRgaMb[MEDIA_MAX_CHN] = {RK_NULL};

void * mpp_vpss_MainBody(void *pvArg);
void * mpp_vpss_AlgBody(void *pvArg);
sint32 mpp_vpss_Alg_Init();
sint32 mpp_vpss_Alg_Fini();


sint64 mpp_vpss_GetTimeTickMs()
{
	struct timespec time = {0, 0};

	clock_gettime(CLOCK_MONOTONIC, &time);
	return ((sint64)time.tv_sec) * 1000 + time.tv_nsec/1000000;
}


sint32 mpp_vpss_GetAlgWidth()
{
    if (BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151) && BOARD_IsNotHardware(BOARD_S_ADA46V1_FRONT) && BOARD_IsNotHardware(BOARD_S_ADA46V1_REAR))
    {
        return PD_ALG_WIDTH;
    }
    else
    {
        return R151_ALG_WIDTH;
    }
}

sint32 mpp_vpss_GetAlgHeight()
{
    if (BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151) && BOARD_IsNotHardware(BOARD_S_ADA46V1_FRONT) && BOARD_IsNotHardware(BOARD_S_ADA46V1_REAR))
    {
        return PD_ALG_HEIGHT;
    }
    else
    {
        return R151_ALG_HEIGHT;
    }
}

sint32 mpp_vpss_GetAlgWidth_90()
{
    if (BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151) && BOARD_IsNotHardware(BOARD_S_ADA46V1_FRONT) && BOARD_IsNotHardware(BOARD_S_ADA46V1_REAR))
    {
        return PD_ALG_WIDTH_90;
    }
    else
    {
        return R151_ALG_WIDTH_90;
    }
}

sint32 mpp_vpss_GetAlgHeight_90()
{
    if (BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151) && BOARD_IsNotHardware(BOARD_S_ADA46V1_FRONT) && BOARD_IsNotHardware(BOARD_S_ADA46V1_REAR))
    {
        return PD_ALG_HEIGHT_90;
    }
    else
    {
        return R151_ALG_HEIGHT_90;
    }
}


sint32 mpp_vpss_SetNetwork(NETWORK_STAT_S *pstNetworkStat)
{
    switch(pstNetworkStat->enNetworkType)
    {
        case NETWORK_TYPE_LAN:
            m_stVpssInfo.stNetworkStat[NETWORK_TYPE_LAN].bExist = pstNetworkStat->bExist;
            print_level(SV_INFO, "lan: %d, wifi: %d\n", m_stVpssInfo.stNetworkStat[NETWORK_TYPE_LAN].bExist,
                        m_stVpssInfo.stNetworkStat[NETWORK_TYPE_WIFI].bExist);
            break;

        case NETWORK_TYPE_WIFI:
            m_stVpssInfo.stNetworkStat[NETWORK_TYPE_WIFI].bExist = pstNetworkStat->bExist;
            print_level(SV_INFO, "lan: %d, wifi: %d\n", m_stVpssInfo.stNetworkStat[NETWORK_TYPE_LAN].bExist,
                        m_stVpssInfo.stNetworkStat[NETWORK_TYPE_WIFI].bExist);
            break;

        default:
            break;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 初始化VPSS模块
 * 输入参数: pstVpssConf --- 视频处理配置参数
 * 输出参数: 无
 * 返回值  : SV_SUCCESS --- 成功
             ERR_NULL_PTR --- 传入参数指针为NULL
             ERR_ILLEGAL_PARAM --- 参数错误
             ERR_NOT_SURPPORT --- 不支持配置
             ERR_SYS_NOTREADY --- 系统未初始化
             SV_FAILURE --- 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Init(MPP_VPSS_CONF_S *pstVpssConf)
{

    sint32 s32Ret = 0, i;
    uint32 u32MaxW, u32MaxH;
    SV_SIZE_S *pu32Sizes = m_stVpssInfo.u32Sizes;

    if (NULL == pstVpssConf)
    {
        return ERR_NULL_PTR;
    }

    if (0 == pstVpssConf->u32ChnNum || pstVpssConf->u32ChnNum > VIM_MAX_CHN_NUM)
    {
        return ERR_ILLEGAL_PARAM;
    }

    for (i = 0; i < NETWORK_TYPE_BUTT; i++)
    {
        m_stVpssInfo.stNetworkStat[i].enNetworkType = i;
    }
    m_stVpssInfo.enSenChipType = pstVpssConf->enSenChipType;

    s32Ret = mpp_vpss_Alg_Init();
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vpss_Alg_Init fail! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    pu32Sizes[0].u32Width   = pstVpssConf->stPriVencSize.u32Width;
    pu32Sizes[0].u32Height  = pstVpssConf->stPriVencSize.u32Height;
    pu32Sizes[1].u32Width   = pstVpssConf->stSubVencSize.u32Width;
    pu32Sizes[1].u32Height  = pstVpssConf->stSubVencSize.u32Height;
    pu32Sizes[2].u32Width   = pstVpssConf->stJpegVencSize.u32Width;
    pu32Sizes[2].u32Height  = pstVpssConf->stJpegVencSize.u32Height;
#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_DMS31V2)
    pu32Sizes[MPP_VPSS_CHN_EXT].u32Height = pstVpssConf->stExtscreenSize.u32Height;
    pu32Sizes[MPP_VPSS_CHN_EXT].u32Width = pstVpssConf->stExtscreenSize.u32Width;
#endif
    for (i=0; i<4; i++)
    {
        print_level(SV_INFO, "pu32Sizes[%d]: w:%d, h:%d\n", i, pu32Sizes[i].u32Width, pu32Sizes[i].u32Height);
    }

    u32MaxW = pstVpssConf->u32MaxW;
    u32MaxH = pstVpssConf->u32MaxH;

    for(i = 0; i < pstVpssConf->u32ChnNum; i++)
    {
        print_level(SV_INFO, "enAlgType:%d\n", pstVpssConf->enAlgType[i]);
        m_stVpssInfo.enAlgType[i] = pstVpssConf->enAlgType[i];
    }

    m_stVpssInfo.enRotateAngle = pstVpssConf->enRotateAngle;
    for (i = 0; i < pstVpssConf->u32ChnNum; i++)
    {
        s32Ret = mpp_vpss_CreateGrp(i, pu32Sizes);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_vpss_CreateGrp[%d] failed! [err=%#x]\n", i, s32Ret);
            return s32Ret;
        }
    }

    for (i = 0; i < pstVpssConf->u32ChnNum; i++)
    {
        s32Ret = mpp_vpss_SetChnMirrorFlip(i, pstVpssConf->bImageMirror, pstVpssConf->bImageFlip);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_vpss_SetChnMirrorFlip failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }
#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
        if(pstVpssConf->enRotateAngle != SV_ROTATION_0)
        {
            s32Ret = mpp_vpss_SetChnRotate(i, pstVpssConf->enRotateAngle);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vpss_SetChnRotate failed! [err=%#x]\n", s32Ret);
                return s32Ret;
            }
        }
#endif
        m_stVpssInfo.enVideoMode[i] = pstVpssConf->enVideoMode;
        sleep_ms(30);
    }

    m_stVpssInfo.u32ChnNum = pstVpssConf->u32ChnNum;
    m_stVpssInfo.bAlgSingalFrame = pstVpssConf->bAlgSingalFrame;
    m_stVpssInfo.pfYuvCallback = pstVpssConf->pfYuvCallback;
    m_stVpssInfo.pfRGBCallback = pstVpssConf->pfRgbCallback;
    m_stVpssInfo.pfBufCallback = pstVpssConf->pfBufCallback;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 去初始化VPSS模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Fini()
{

    sint32 s32Ret = 0, i;

    s32Ret = mpp_vpss_Alg_Fini();
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vpss_Alg_Fini failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    s32Ret = mpp_vpss_DestroyGrp(0);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vpss_DestroyGrp failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 启动VPSS模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Start()
{
    sint32 s32Ret = 0, i, j, index;
    uint32 u32Tid = 0;
    static int rchannel[MPP_VPSS_TOTAL_CHN] = {0};
    pthread_attr_t 	attr;
    m_stVpssInfo.bRunning = SV_TRUE;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);       //设置为分离线程
    for(i = 0; i < m_stVpssInfo.u32ChnNum; i ++)    // i 表示摄像头通道数
    {
        for(j = 0; j < MPP_VPSS_CHN_BUTT; j++)      // j 表示摄像头一出多通道数
        {
            if(j == MPP_VPSS_CHN_VO)    /* VO通道由VO/VMIX拉取 */
                continue;

            if(j == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[i] == ALG_OFF)
                continue;

            index = j + i * MPP_VPSS_CHN_BUTT;
            rchannel[index] = index;

            if(j != MPP_VPSS_CHN_ALG)
            {
                s32Ret = pthread_create(&u32Tid, &attr, mpp_vpss_MainBody, &rchannel[index]);
            }
            else
            {
                s32Ret = pthread_create(&u32Tid, &attr, mpp_vpss_AlgBody, &rchannel[index]);
            }

            if(0 != s32Ret)
            {
                print_level(SV_ERROR, "Start thread[%d %d] for VPSS failed! [err: %s]\n", i, j, strerror(errno));
                return s32Ret;
            }
            m_stVpssInfo.u32Tid[index] = u32Tid;
        }
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 停止VPSS模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Stop()
{
    sint32 s32Ret = 0, i, j, index;
    void * pvRetval = NULL;

    m_stVpssInfo.bRunning = SV_FALSE;
    for(i = 0; i < m_stVpssInfo.u32ChnNum; i++)
    {
        for(j = 0; j < MPP_VPSS_CHN_BUTT; j++)
        {
            if(j == MPP_VPSS_CHN_VO)
                continue;
            index = j + i * MPP_VPSS_CHN_BUTT;
            //s32Ret = pthread_join(m_stVpssInfo.u32Tid[index], &pvRetval);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "Stop thread for VENC failed! [err=%d]\n", s32Ret);
                return s32Ret;
            }
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 暂停VPSS模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Interrupt(SV_BOOL bInterrupt)
{
    int i, j;
    for(i = 0; i < m_stVpssInfo.u32ChnNum * MPP_VPSS_CHN_BUTT; i ++)
    {
        for(j = 0; j < MPP_VPSS_CHN_BUTT; j++)
        {

            m_stVpssInfo.bInterrupt[i] = bInterrupt;
        }
    }

    return SV_SUCCESS;
}

static sint32 mpp_vpss_getArrayIdx(uint32 *array, uint32 elem, sint32 len)
{
    sint32 i, idx = -1;
    for(i = 0; i < len; i++)
    {
        if(array[i] == elem)
        {
            idx = i;
            break;
        }
    }
    return idx;
}

/******************************************************************************
 * 函数功能: VPSS算法初始化
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Alg_Init()
{
    sint32 s32Ret;
    MS_Fini();
#if ALG_MUTLIT_BUFFER
    MH_Fini();
#endif

    s32Ret = MS_Init();
    if(s32Ret != NULL)
    {
        return SV_FAILURE;
    }
#if ALG_MUTLIT_BUFFER
    s32Ret = MH_Init();
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MH_Init failed!\n");
        return SV_FAILURE;
    }

    s32Ret = MH_Pretreat();
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MH_Pretreat failed!\n");
        return SV_FAILURE;
    }
#endif

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VPSS算法去初始化
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Alg_Fini()
{
    sint32 s32Ret;
    s32Ret = MS_Fini();
    if(s32Ret != NULL)
    {
        return SV_FAILURE;
    }
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VPSS模块线程体(控制主码流通道、子码流通道和图片流通道)
 * 输入参数: pstVpssInfo --- 视频处理控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_vpss_MainBody(void *pvArg)
{
    sint32 s32Ret = 0;
    void *mb = NULL, *mb_s = NULL;
    int channel = *((int*)pvArg);
    sint32 s32ViChn, s32VpssChn;
    char thread_name[32];
    MPP_VPSS_INFO_S *pstVpssInfo = (MPP_VPSS_INFO_S *)&m_stVpssInfo;

    s32ViChn = channel / MPP_VPSS_CHN_BUTT;
    s32VpssChn = channel % MPP_VPSS_CHN_BUTT;

    print_level(SV_INFO, "s32ViChn:%d s32VpssChn:%d channel:%d\n", s32ViChn, s32VpssChn, channel);
    sprintf(thread_name, "mpp_vpss_body[%d %d]", s32ViChn, s32VpssChn);
    s32Ret = prctl(PR_SET_NAME, thread_name);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }
#if (BOARD == BOARD_ADA32IR)
    MPP_RETURN(s32VpssChn);
#endif
    print_level(SV_INFO, "++mpp_vpss_MainBody start\n");
    while (pstVpssInfo->bRunning)
    {
        if(pstVpssInfo->bInterrupt[channel])
        {
            mpp_vpss_ReleaseFrame(&mb_s);
            //print_level(SV_INFO, "skip [%d %d] fail\n", channel / MPP_VPSS_CHN_BUTT, channel % MPP_VPSS_CHN_BUTT);
            sleep_ms(30);
            continue;
        }

        s32Ret = mpp_vpss_GetFrame(s32ViChn, s32VpssChn, &mb);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mpp_vpss_GetFrame[%d %d] fail\n", s32ViChn, s32VpssChn);
            sleep_ms(30);
            continue;
        }

#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_DMS31V2))
        if(s32VpssChn != MPP_VPSS_CHN_EXT)
#endif
        {
            s32Ret = mpp_venc_SetFrame(s32ViChn, s32VpssChn, mb);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "mpp_venc_SetFrame[%d %d] fail\n", s32ViChn, s32VpssChn);
                mpp_vpss_ReleaseFrame(&mb);
                continue;
            }
#if (BOARD == BOARD_ADA32IR)
            if (s32VpssChn == MPP_VPSS_CHN_PRI)
            {
                if(m_stVpssInfo.bPictureStream == SV_TRUE)
                {
                    s32Ret = mpp_venc_SetFrame(s32ViChn, MPP_VPSS_CHN_JPEG, mb);
                    if(s32Ret != SV_SUCCESS)
                    {
                        print_level(SV_INFO, "mpp_venc_SetFrame[%d %d] fail\n", s32ViChn, s32VpssChn);
                        mpp_vpss_ReleaseFrame(&mb);
                        continue;
                    }
                }
            }
#endif
        }

        mpp_vpss_ReleaseFrame(&mb_s);
        mb_s = mb;
        mb = NULL;
    }

    mpp_vpss_ReleaseFrame(&mb_s);

    print_level(SV_INFO, "++mpp_venc_MainBody end\n");
    return NULL;
}


/******************************************************************************
 * 函数功能: VPSS模块线程体(控制算法通道)
 * 输入参数: pstVpssInfo --- 视频处理控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_vpss_AlgBody(void *pvArg)
{
    sint32 s32Ret = 0, i;
    uint32 u32Fd;
    uint64 u64Pts = 1, u64PtsTmp = 0;
    sint32 s32ViChn, s32VpssChn;
    sint32 s32Idx, s32ClearIdx, s32ClearMbIdx;
    struct timespec tvBegin, tvEnd;
    void *mb = NULL;
    void *szMB[MPP_VPSS_ALG_BUF_NUM] = {NULL};
    int channel = *((int*)pvArg);
    char thread_name[32];
    MPP_VPSS_INFO_S *pstVpssInfo = (MPP_VPSS_INFO_S *)&m_stVpssInfo;
    memset(szMB, NULL, sizeof(szMB));
    uint64 u64PtsLast = 0;
    sint64 s64Now = 0, s64Last = 0;
    uint64 u64DiffPts = 0ll;

    sprintf(thread_name, "mpp_vpss_AlgBody[%d]", channel);
    s32Ret = prctl(PR_SET_NAME, thread_name);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    SV_BOOL bStartClear = SV_FALSE;
    m_stVpssInfo.bAlgSingalFrame = SV_FALSE;        /* optalert客户调试，先关掉这个模式 */

    s32ViChn = channel / MPP_VPSS_CHN_BUTT;
    s32VpssChn = channel %  MPP_VPSS_CHN_BUTT;

#if ALG_MUTLIT_BUFFER
    /********************************************/
    /* 和算法同步数据的初始化 */

    uint32 u32BufCnt = MPP_VPSS_ALG_BUF_NUM;
    if (m_stVpssInfo.bAlgSingalFrame)
    {
        u32BufCnt = 1;
    }

    print_level(SV_INFO, "++mpp_vpss_AlgBody Init, bAlgSingalFrame: %d, bufCnt: %d\n", m_stVpssInfo.bAlgSingalFrame, u32BufCnt);
    for (i = 0; i < u32BufCnt; )
    {
        s32Ret = mpp_vpss_GetFrame(s32ViChn, s32VpssChn, &szMB[i]);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "mpp_vpss_GetFrame[%d %d] fail\n", s32ViChn, s32VpssChn);
            sleep_ms(30);
            continue;
        }

        u32Fd = RK_MPI_MB_GetFD(szMB[i]);
        pstVpssInfo->stVpssAlgInfo.u32FD[s32ViChn][i] = u32Fd;
        i++;
    }

    for (i = 0; i < u32BufCnt; i++)
    {
        mpp_vpss_ReleaseFrame(&szMB[i]);
    }

    pstVpssInfo->stVpssAlgInfo.bInit[s32ViChn] = SV_TRUE;
    s32Ret = MH_Setup(s32ViChn);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MH_Setup failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    /*************************************************/

    if (m_stVpssInfo.bAlgSingalFrame)
    {
        if (MS_GetValue(s32ViChn) >= 1)
        {
            print_level(SV_INFO, "MS value >= 1, need to MS_P first!\n");
            s32Ret = MS_P(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "MS_V[%d] fail\n", 0);
            }
        }
    }
    else
    {
        if (MS_GetValue(s32ViChn) <= 0)
        {
            print_level(SV_INFO, "MS value <= 0, need to MS_V first!\n");
            s32Ret = MS_V(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "MS_V[%d] fail\n", 0);
            }
        }
    }
#endif

    print_level(SV_INFO, "++mpp_vpss_AlgBody start\n");
    while (pstVpssInfo->bRunning)
    {
        if(pstVpssInfo->bInterrupt[channel])
        {
            sleep_ms(30);
            continue;
        }

        //s64Last = mpp_vpss_GetTimeTickMs();
        s32Ret = mpp_vpss_GetFrame(s32ViChn, s32VpssChn, &mb);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mpp_vpss_GetFrame[%d %d] fail\n", s32ViChn, s32VpssChn);
            sleep_ms(30);
            continue;
        }
        //s64Now = mpp_vpss_GetTimeTickMs();
        //print_level(SV_INFO, "vpss eclipse: %dms\n", s64Now - s64Last);

#if ALG_MUTLIT_BUFFER
        if (m_stVpssInfo.bAlgSingalFrame)
        {
            pstVpssInfo->stVpssAlgInfo.u32FD[s32ViChn][0] = RK_MPI_MB_GetFD(mb);
            pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0] = RK_MPI_MB_GetTimestamp(mb);
            pstVpssInfo->stVpssAlgInfo.bInit[s32ViChn] = SV_TRUE;
            MH_SetRW(s32ViChn, 0, pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0]);
            //print_level(SV_INFO, "alg pts: %lld, last: %lld, interval: %lld\n", pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0], u64PtsLast, pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0] - u64PtsLast);
            u64PtsLast = pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0];

            s32Ret = MS_V(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MS_V[%d] fail\n", 0);
                mpp_vpss_ReleaseFrame(&mb);
                continue;
            }

            sleep_ms(2);

            s32Ret = MS_P(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MS_P[%d] fail\n", 0);
                mpp_vpss_ReleaseFrame(&mb);
                continue;
            }

            s32Ret = mpp_vpss_ReleaseFrame(&mb);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "mpp_vpss_GetFrame[%d] fail\n", channel);
                sleep_ms(2);
                continue;
            }
        }
        else
        {
            u32Fd = RK_MPI_MB_GetFD(mb);

            s32Ret = MS_P(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "MS_P[%d] fail\n", s32ViChn);
                mpp_vpss_ReleaseFrame(&mb);
                continue;
            }

            /* 清理多余的图片帧 */
            s32ClearIdx = -1;
            s32ClearMbIdx = -1;
            u64Pts = 0;
            for(i = 0; i < MPP_VPSS_ALG_BUF_NUM; i++)
            {
                if(szMB[i] != NULL)
                {
                    u32Fd = RK_MPI_MB_GetFD(szMB[i]);
                    s32Idx = mpp_vpss_getArrayIdx(pstVpssInfo->stVpssAlgInfo.u32FD[s32ViChn], u32Fd, MPP_VPSS_ALG_BUF_NUM);
                    MH_GetPts(s32ViChn, s32Idx, &u64PtsTmp);

                    //print_level(SV_INFO, "s32Idx: %d, u64PtsTmp: %lld pts: %lld, write: %d\n", s32Idx, u64PtsTmp, u64Pts, MH_IsWrite(s32ViChn, s32Idx));
                    if (s32Idx >= 0 && MH_IsWrite(s32ViChn, s32Idx))
                    {
                        if (0 == u64Pts)
                        {
                            u64Pts = u64PtsTmp;
                            s32ClearIdx = s32Idx;
                            s32ClearMbIdx = i;
                        }
                        else if (u64PtsTmp < u64Pts)
                        {
                            //print_level(SV_INFO, "s32Idx: %d, u64PtsTmp: %lld pts: %lld\n", s32Idx, u64PtsTmp, u64Pts);
                            u64Pts = u64PtsTmp;
                            s32ClearIdx = s32Idx;
                            s32ClearMbIdx = i;
                        }
                    }
                }
            }

            if (s32ClearIdx >= 0 && s32ClearMbIdx >= 0)
            {
                //print_level(SV_INFO, "set s32ClearIdx: %d forbid, release buf: %d, pts: %lld\n", s32ClearIdx, s32ClearMbIdx, u64Pts);
                MH_SetForbid(s32ViChn, s32ClearIdx, u64Pts);

                u32Fd = RK_MPI_MB_GetFD(szMB[s32ClearMbIdx]);
                mpp_vpss_ReleaseFrame(&szMB[s32ClearMbIdx]);
            }

            /* 增加可读写块 */
            for(i = 0; i < MPP_VPSS_ALG_BUF_NUM; i++)
            {
                if(szMB[i] == NULL)
                {
                    szMB[i] = mb;
                    u32Fd = RK_MPI_MB_GetFD(szMB[i]);
                    mpp_sys_GetDiffPts(&u64DiffPts);
                    u64Pts = RK_MPI_MB_GetTimestamp(szMB[i]) + u64DiffPts;
                    s32Idx = mpp_vpss_getArrayIdx(pstVpssInfo->stVpssAlgInfo.u32FD[s32ViChn], u32Fd, MPP_VPSS_ALG_BUF_NUM);
                    if(s32Idx >= 0)
                    {
                        MH_SetRW(s32ViChn, s32Idx, u64Pts);
                        //print_level(SV_INFO, "s32Idx: %d, pts: %lld\n", s32Idx, u64Pts);
                    }

                    break;
                }
            }

            s32Ret = MS_V(s32ViChn);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_INFO, "MS_V[%d] fail\n", 0);
                mpp_vpss_ReleaseFrame(&mb);
                continue;
            }
        }
#else
        pstVpssInfo->stVpssAlgInfo.u32FD[s32ViChn][0] = RK_MPI_MB_GetFD(mb);
        pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0] = RK_MPI_MB_GetTimestamp(mb);
        pstVpssInfo->stVpssAlgInfo.bInit[s32ViChn] = SV_TRUE;
        //print_level(SV_INFO, "alg pts: %lld, last: %lld, interval: %lld\n", pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0], u64PtsLast, pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0] - u64PtsLast);
        u64PtsLast = pstVpssInfo->stVpssAlgInfo.u64Pts[s32ViChn][0];

        s32Ret = MS_V(s32ViChn);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "MS_V[%d] fail\n", 0);
            mpp_vpss_ReleaseFrame(&mb);
            continue;
        }

        sleep_ms(2);

        s32Ret = MS_P(s32ViChn);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "MS_V[%d] fail\n", 0);
            mpp_vpss_ReleaseFrame(&mb);
            continue;
        }

        s32Ret = mpp_vpss_ReleaseFrame(&mb);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "mpp_vpss_GetFrame[%d] fail\n", channel);
            sleep_ms(2);
            continue;
        }
#endif
    }

    print_level(SV_INFO, "++mpp_vpss_AlgBody end\n");
    return NULL;
}


/******************************************************************************
 * 函数功能: VPSS获取算法BUF的FD句柄
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Alg_GetFD(int *pfd, int devIdx, int bufIdx)
{

    if(devIdx >= 1)
    {
        print_level(SV_ERROR, "idx:%d is invalid!\n", devIdx);
        return SV_FAILURE;
    }

    if(!m_stVpssInfo.stVpssAlgInfo.bInit[devIdx])
    {
        return SV_FAILURE;
    }
#if ALG_MUTLIT_BUFFER
    *pfd = m_stVpssInfo.stVpssAlgInfo.u32FD[devIdx][bufIdx];
    print_level(SV_INFO, "bufIdx: %d, fd: %d\n", bufIdx, *pfd);
#else
	*pfd = m_stVpssInfo.stVpssAlgInfo.u32FD[devIdx][0];
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VPSS释放算法BUF的FD句柄
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Alg_ReleaseFD(int *pfd, int devIdx)
{
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VPSS获取算法的图片尺寸
 * 输入参数: devIdx --- 通道号
 * 输出参数: pWidth --- 宽
             pHeight --- 高
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_Alg_GetRes(int *pWidth, int *pHeight, int devIdx)
{

    if(devIdx >= 1)
    {
        print_level(SV_ERROR, "devIdx:%d is invalid!\n", devIdx);
        return SV_FAILURE;
    }

    if (0 == m_stVpssInfo.stVpssAlgInfo.u32Width || 0 == m_stVpssInfo.stVpssAlgInfo.u32Height)
    {
        return SV_FAILURE;
    }

    *pWidth = m_stVpssInfo.stVpssAlgInfo.u32Width;
    *pHeight = m_stVpssInfo.stVpssAlgInfo.u32Height;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 创建VPSS通道组
 * 输入参数: s32GrpId --- 通道组ID
             u32MaxW --- 最大图像宽度
             u32MaxH --- 最大图像高度
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_CreateGrp(sint32 s32GrpId, SV_SIZE_S *pstSize)
{
    RK_S32 s32Ret = 0, i;
    RGA_CHN RgaChn;
    RGA_ATTR_S stRgaAttr = {0};
    sint32 s32ImgType = 0;
    SV_BOOL bRotate = (m_stVpssInfo.enRotateAngle == SV_ROTATION_90 || m_stVpssInfo.enRotateAngle == SV_ROTATION_270) ? SV_TRUE : SV_FALSE;
    //RGA_FLIP_E stRgaFlip = m_stVpssInfo.enFlip;

    stRgaAttr.stImgIn.u32X          = 0;
    stRgaAttr.stImgIn.u32Y          = 0;
    stRgaAttr.stImgIn.imgType       = IMAGE_TYPE_NV12;

    if(BOARD_GetVersion() == BOARD_ADA47V1_V1)
    {
        stRgaAttr.stImgIn.u32Width = 3840;
        stRgaAttr.stImgIn.u32Height = 2160;
    }
    else if (SEN_TYPE_OV9281 == m_stVpssInfo.enSenChipType)
    {
        stRgaAttr.stImgIn.u32Width = 1280;
        stRgaAttr.stImgIn.u32Height = 800;
    }
    else
    {
        stRgaAttr.stImgIn.u32Width = 1920;
        stRgaAttr.stImgIn.u32Height = 1080;
    }
    stRgaAttr.stImgIn.u32HorStride = stRgaAttr.stImgIn.u32Width;
    stRgaAttr.stImgIn.u32VirStride = stRgaAttr.stImgIn.u32Height;

    for(i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {
        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[s32GrpId] == ALG_OFF)
            continue;

#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA32C4)
        if (i == MPP_VPSS_CHN_VO)
            continue;
#endif
#if (BOARD == BOARD_ADA32IR)
        MPP_CONTINUE(i);
#endif

        RgaChn = i + s32GrpId * MPP_VPSS_CHN_BUTT;
        stRgaAttr.u16Rotaion            = 0;
        stRgaAttr.stImgOut.u32X         = 0;
        stRgaAttr.stImgOut.u32Y         = 0;

        switch(i)
        {
            case MPP_VPSS_CHN_VO:
                stRgaAttr.stImgOut.u32Width  = 1920;
                stRgaAttr.stImgOut.u32Height = 1080;
                stRgaAttr.stImgOut.u32HorStride = 1920;
                stRgaAttr.stImgOut.u32VirStride = 1080;
                stRgaAttr.stImgOut.imgType      = MPP_VPSS_TMP_FORMAT;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            case MPP_VPSS_CHN_ALG:
                if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_DMS)
                {
                    stRgaAttr.stImgOut.u32Width = 1280;
                    stRgaAttr.stImgOut.u32Height = 720;
                    stRgaAttr.stImgOut.u32HorStride = 1280;
                    stRgaAttr.stImgOut.u32VirStride = 720;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                }
                else if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_ADAS || m_stVpssInfo.enAlgType[s32GrpId] == ALG_PDS ||
                       m_stVpssInfo.enAlgType[s32GrpId] == ALG_APC)
                {
                    if (BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151) && BOARD_IsNotHardware(BOARD_S_ADA46V1_FRONT) && BOARD_IsNotHardware(BOARD_S_ADA46V1_REAR))
                    {
                        stRgaAttr.stImgOut.u32Width     = max(PD_ALG_WIDTH, PD_ALG_HEIGHT_90);
                        stRgaAttr.stImgOut.u32Height    = max(PD_ALG_HEIGHT, PD_ALG_WIDTH_90);
                    }
                    else
                    {
                        stRgaAttr.stImgOut.u32Width     = max(R151_ALG_WIDTH, R151_ALG_HEIGHT_90);
                        stRgaAttr.stImgOut.u32Height    = max(R151_ALG_HEIGHT, R151_ALG_WIDTH_90);
                    }
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }
                else if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_ZOOM)
                {
                    stRgaAttr.stImgOut.u32Width     = 608;
                    stRgaAttr.stImgOut.u32Height    = 352;
                    stRgaAttr.stImgOut.u32HorStride = 608;
                    stRgaAttr.stImgOut.u32VirStride = 352;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }

                if (ARG_IsExist("algWidth"))
                {
                    stRgaAttr.stImgOut.u32Width = ARG_GetIntValue("algWidth");
                    stRgaAttr.stImgOut.u32HorStride = ARG_GetIntValue("algWidth");
                }

                if (ARG_IsExist("algHeight"))
                {
                    stRgaAttr.stImgOut.u32Height    = ARG_GetIntValue("algHeight");
                    stRgaAttr.stImgOut.u32VirStride = ARG_GetIntValue("algHeight");
                }

                /* 解析传进来的算法图片格式类型 */
                if (ARG_IsExist("algImgType"))
                {
                    s32ImgType = ARG_GetIntValue("algImgType");
                    switch (s32ImgType)
                    {
                        case 0:
                            stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                            break;
                        case 1:
                            stRgaAttr.stImgOut.imgType = IMAGE_TYPE_RGB888;
                            break;
                        case 2:
                            stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                            break;
                        default:
                            print_level(SV_WARN, "not support imgType option: %d\n", s32ImgType);
                            if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_DMS)
                            {
                                stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                            }
                            else if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_ADAS || m_stVpssInfo.enAlgType[s32GrpId] == ALG_PDS ||
                                    m_stVpssInfo.enAlgType[s32GrpId] == ALG_APC)
                            {
                                stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                            }
                            break;
                    }
                }

                m_stVpssInfo.stVpssAlgInfo.u32Width = stRgaAttr.stImgOut.u32Width;
                m_stVpssInfo.stVpssAlgInfo.u32Height = stRgaAttr.stImgOut.u32Height;
                print_level(SV_INFO, "algWidth: %d, algHeight: %d\n", stRgaAttr.stImgOut.u32Width, stRgaAttr.stImgOut.u32Height);

                stRgaAttr.bEnBufPool            = RK_TRUE;
#if ALG_MUTLIT_BUFFER
                stRgaAttr.u16BufPoolCnt         = MPP_VPSS_ALG_BUF_NUM;
#else
				stRgaAttr.u16BufPoolCnt         = 1;
#endif
                break;

#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_DMS31V2))
            case MPP_VPSS_CHN_EXT:
                stRgaAttr.stImgOut.u32Width  = pstSize[i].u32Width;
                stRgaAttr.stImgOut.u32Height = pstSize[i].u32Height;
                stRgaAttr.stImgOut.u32HorStride = pstSize[i].u32Width;
                stRgaAttr.stImgOut.u32VirStride = pstSize[i].u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_UYVY422;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
#endif
            default:
                print_level(SV_INFO, "[%d]\n", i);
                stRgaAttr.stImgOut.u32Width     = pstSize[i].u32Width;
                stRgaAttr.stImgOut.u32Height    = pstSize[i].u32Height;
                stRgaAttr.stImgOut.u32HorStride = pstSize[i].u32Width;
                stRgaAttr.stImgOut.u32VirStride = pstSize[i].u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_NV12;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
        }

        print_level(SV_INFO, "[%d]\n", i);
        printf_RgaAttr(stRgaAttr);

        s32Ret = RK_MPI_RGA_CreateChn(RgaChn, &stRgaAttr);
        if (s32Ret != RK_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_CreateChn[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }
    }

    if (BOARD_IsCustomer(BOARD_C_ADA32V2_R151) || BOARD_IsHardware(BOARD_S_ADA46V1_FRONT) || BOARD_IsHardware(BOARD_S_ADA46V1_REAR))
    {
        if (!bRotate && R151_ALG_WIDTH < R151_ALG_HEIGHT_90)
        {
            s32Ret = RK_MPI_RGA_GetChnAttr(MPP_VPSS_CHN_ALG, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", MPP_VPSS_CHN_ALG, s32Ret);
                return SV_FAILURE;
            }

            if (ARG_IsExist("algWidth"))
            {
                stRgaAttr.stImgOut.u32Width     = ARG_GetIntValue("algWidth");
                stRgaAttr.stImgOut.u32HorStride = ARG_GetIntValue("algWidth");
            }
            else
            {
                stRgaAttr.stImgOut.u32Width     = mpp_vpss_GetAlgWidth();
                stRgaAttr.stImgOut.u32HorStride = mpp_vpss_GetAlgWidth();
            }

            if (ARG_IsExist("algHeight"))
            {
                stRgaAttr.stImgOut.u32Height    = ARG_GetIntValue("algHeight");
                stRgaAttr.stImgOut.u32VirStride = ARG_GetIntValue("algHeight");
            }
            else
            {
                stRgaAttr.stImgOut.u32Height    = mpp_vpss_GetAlgHeight();
                stRgaAttr.stImgOut.u32VirStride = mpp_vpss_GetAlgHeight();
            }

            m_stVpssInfo.stVpssAlgInfo.u32Width = stRgaAttr.stImgOut.u32Width;
            m_stVpssInfo.stVpssAlgInfo.u32Height = stRgaAttr.stImgOut.u32Height;
            print_level(SV_INFO, "algWidth: %d, algHeight: %d\n", stRgaAttr.stImgOut.u32Width, stRgaAttr.stImgOut.u32Height);

            s32Ret = RK_MPI_RGA_SetChnAttr(MPP_VPSS_CHN_ALG, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", MPP_VPSS_CHN_ALG, s32Ret);
                return SV_FAILURE;
            }
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 销毁VPSS通道组
 * 输入参数: s32GrpId --- 通道组ID
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_DestroyGrp(sint32 s32GrpId)
{

    RK_S32 s32Ret = 0, i;
    RGA_CHN RgaChn;

    for (i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {

        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[s32GrpId] == ALG_OFF)
            continue;

        RgaChn = i + s32GrpId * MPP_VPSS_CHN_BUTT;
        s32Ret = RK_MPI_RGA_DestroyChn(RgaChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_DestroyChn failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 重新创建Vpss通道
 * 输入参数: s32Chn          ---  视频源通道
             s32VpssChn  ---  VPSS通道号
             u32Size      --- 通道尺寸
             bTransfor   ---  几何变换使能
             bMirror     ---  使能镜像
             bFlip            使能翻转
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_ReCreateChannel(sint32 s32Chn, sint32 s32VpssChn, SV_SIZE_S u32Size)
{
    sint32 s32Ret = 0, i;
    sint32 s32ViChn = 0, s32VpssGroup = 0;
    RGA_ATTR_S stRgaAttr = {0};
    sint32 rchannel = 0;

    if(s32Chn < 0 || s32Chn >= MEDIA_IN_CHN)
        return ERR_ILLEGAL_PARAM;

    if(s32VpssChn < 0 || s32VpssChn >= MPP_VPSS_CHN_BUTT)
        return ERR_ILLEGAL_PARAM;
#if (BOARD == BOARD_ADA32IR)
    MPP_RETURN(s32VpssChn);
#endif

    rchannel = s32Chn * MPP_VPSS_CHN_BUTT + s32VpssChn;
    s32Ret = RK_MPI_RGA_GetChnAttr(rchannel, &stRgaAttr);
    if (s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d][%d] failed! [err=%d]\n", rchannel, s32Ret);
        return SV_FAILURE;
    }

    s32ViChn = s32Chn;
    s32VpssGroup = 0;
    s32Ret = mpp_sys_ViVpssChnUnBind(s32ViChn, s32VpssGroup, rchannel);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_sys_ViVpssChnUnBind[%d][%d] failed! [err=%#x]\n", s32Chn, s32VpssChn, s32Ret);
        return SV_FAILURE;
    }

    sleep_ms(10);
    s32Ret = RK_MPI_RGA_DestroyChn(rchannel);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_DestroyChn failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    sleep_ms(10);


    stRgaAttr.stImgIn.u32X          = 0;
    stRgaAttr.stImgIn.u32Y          = 0;
    stRgaAttr.stImgIn.imgType       = IMAGE_TYPE_NV12;
    stRgaAttr.u16Rotaion            = 0;
    stRgaAttr.stImgOut.u32X         = 0;
    stRgaAttr.stImgOut.u32Y         = 0;
    stRgaAttr.bEnBufPool            = RK_TRUE;
    stRgaAttr.u16BufPoolCnt         = 3;
    switch(s32VpssChn)
    {
#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_DMS31V2))
        case MPP_VPSS_CHN_EXT:
            stRgaAttr.stImgOut.imgType  = IMAGE_TYPE_UYVY422;
            break;
#endif
        default:
            stRgaAttr.stImgOut.imgType  = IMAGE_TYPE_NV12;
            break;
    }

    stRgaAttr.stImgOut.u32Width     = u32Size.u32Width;
    stRgaAttr.stImgOut.u32Height    = u32Size.u32Height;
    stRgaAttr.stImgOut.u32HorStride = u32Size.u32Width;
    stRgaAttr.stImgOut.u32VirStride = u32Size.u32Height;

    print_level(SV_INFO, "RK_MPI_RGA_CreateChn[%d %d]: u32Width:%d, u32Height:%d\n", s32Chn, s32VpssChn, stRgaAttr.stImgOut.u32Width, stRgaAttr.stImgOut.u32Height);

    s32Ret = RK_MPI_RGA_CreateChn(rchannel, &stRgaAttr);
    if (s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_CreateChn[%d] failed! [err=%d]\n", rchannel, s32Ret);
        return SV_FAILURE;
    }


    s32Ret = mpp_sys_ViVpssChnBind(s32ViChn, s32VpssGroup, rchannel);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_DestroyChn failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }


    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置通道画面是否镜像或反转
 * 输入参数: s32Chn         --- 视频源头通道
             s32VpssChn --- VPSS通道号
             bMirror    --- 是否水平翻转
             bFlip      --- 是否垂直翻转
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_SetChnMirrorFlip(sint32 s32Chn, SV_BOOL bMirror, SV_BOOL bFlip)
{

    sint32 s32Ret = 0, i;
    uint32 enFlip;
    RGA_CHN RgaChn;
    RGA_ATTR_S stRgaAttr;

    if (m_stVpssInfo.enSenChipType == SEN_TYPE_GC2053 || m_stVpssInfo.enSenChipType == SEN_TYPE_GC2093)
    {
        bMirror = !bMirror;
        bFlip = !bFlip;
    }

#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA32IR || (BOARD == BOARD_ADA47V1) || (BOARD == BOARD_HDW845V1)|| (BOARD == BOARD_ADA32C4))
    return SV_SUCCESS;
#endif

    if (s32Chn < 0 || s32Chn > 3)
    {
        return ERR_INVALID_CHNID;
    }

    if(bMirror == 0 && bFlip == 0)
    {
        enFlip = RGA_FLIP_NULL;
    }
    else if(bMirror == 0 && bFlip == 1)
    {
        enFlip = RGA_FLIP_V;
    }
    else if(bMirror == 1 && bFlip == 0)
    {
        enFlip = RGA_FLIP_H;
    }
    else if(bMirror == 1 && bFlip == 1)
    {
        enFlip = RGA_FLIP_HV;
    }

    print_level(SV_INFO, "bMirror:%d, bFlip:%d, enFlip:%d\n", bMirror, bFlip, enFlip);

    for(i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {
        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[s32Chn] == ALG_OFF)
            continue;

#if (BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4))
        if (i == MPP_VPSS_CHN_VO)
            continue;
#endif
#if (BOARD == BOARD_ADA32IR)
        MPP_CONTINUE(i);
#endif

        memset(&stRgaAttr, 0x00, sizeof(stRgaAttr));

        RgaChn = i + s32Chn * MPP_VPSS_CHN_BUTT;
        s32Ret = RK_MPI_RGA_GetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }

        if (stRgaAttr.enFlip == enFlip)
            continue;
        else
            print_level(SV_INFO, "stRgaAttr.enFlip:%d, enFlip:%d\n", stRgaAttr.enFlip, enFlip);

        stRgaAttr.enFlip = enFlip;
        switch(i)
        {
#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_DMS31V2))
            case MPP_VPSS_CHN_EXT:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_UYVY422;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
#endif
            case MPP_VPSS_CHN_VO:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = MPP_VPSS_TMP_FORMAT;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            case MPP_VPSS_CHN_ALG:
                if(m_stVpssInfo.enAlgType[s32Chn] == ALG_DMS)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                }
                else if(m_stVpssInfo.enAlgType[s32Chn] == ALG_ADAS || m_stVpssInfo.enAlgType[s32Chn] == ALG_PDS)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }
                stRgaAttr.bEnBufPool            = RK_TRUE;
#if ALG_MUTLIT_BUFFER
                stRgaAttr.u16BufPoolCnt         = MPP_VPSS_ALG_BUF_NUM;
#else
				stRgaAttr.u16BufPoolCnt         = 1;
#endif
                break;
            default:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_NV12;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            }

        print_level(SV_INFO, "[%d]\n", i);
        printf_RgaAttr(stRgaAttr);

        s32Ret = RK_MPI_RGA_SetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }
        print_level(SV_INFO, "[%d] flip:%d, rotation:%d\n", i, enFlip, stRgaAttr.u16Rotaion);
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置通道画面顺时针旋转角度
 * 输入参数: s32Chn --- VPSS通道号
             u32Angle --- 旋转角度
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_SetChnRotate(sint32 s32Chn, SV_ROT_ANGLE_E enAngle)
{
    sint32 s32Ret = 0, i;
    uint32 enFlip;
    RGA_CHN RgaChn;
    RGA_ATTR_S stRgaAttr;
    uint16 u16Rotaion = 0;

    switch(enAngle)
    {
        case SV_ROTATION_0:
            u16Rotaion = 0;
            break;
        case SV_ROTATION_90:
            u16Rotaion = 270;
            break;
        case SV_ROTATION_180:
            u16Rotaion = 180;
            break;
        case SV_ROTATION_270:
            u16Rotaion = 90;
            break;
        default:
            print_level(SV_ERROR, "enAgle:%d is illegal!\n", enAngle);
            return SV_FAILURE;
    }


    for(i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {
        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[s32Chn] == ALG_OFF)
            continue;
#if (BOARD == BOARD_ADA32IR)
        MPP_CONTINUE(i);
#endif
        if(i == MPP_VPSS_CHN_VO || i == MPP_VPSS_CHN_EXT)   /* VO 不旋转 */
            continue;

        memset(&stRgaAttr, 0x00, sizeof(stRgaAttr));

        RgaChn = i + s32Chn * MPP_VPSS_CHN_BUTT;
        s32Ret = RK_MPI_RGA_GetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }

        if (stRgaAttr.u16Rotaion == u16Rotaion)
            continue;


        stRgaAttr.u16Rotaion = u16Rotaion;
        switch(i)
        {
#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_DMS31V2))
            case MPP_VPSS_CHN_EXT:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_UYVY422;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
#endif
            case MPP_VPSS_CHN_VO:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = MPP_VPSS_TMP_FORMAT;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            case MPP_VPSS_CHN_ALG:
                if(m_stVpssInfo.enAlgType[s32Chn] == ALG_DMS)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                }
                else if(m_stVpssInfo.enAlgType[s32Chn] == ALG_ADAS || m_stVpssInfo.enAlgType[s32Chn] == ALG_PDS)
                {
                    if (enAngle == SV_ROTATION_0 || enAngle == SV_ROTATION_180)   /* size大小相同,可以直接修改,不需要重建 */
                    {
                        if (ARG_IsExist("algWidth"))
                        {
                            stRgaAttr.stImgOut.u32Width     = ARG_GetIntValue("algWidth");
                            stRgaAttr.stImgOut.u32HorStride = ARG_GetIntValue("algWidth");
                        }
                        else
                        {
                            stRgaAttr.stImgOut.u32Width     = mpp_vpss_GetAlgWidth();
                            stRgaAttr.stImgOut.u32HorStride = mpp_vpss_GetAlgWidth();
                        }

                        if (ARG_IsExist("algHeight"))
                        {
                            stRgaAttr.stImgOut.u32Height    = ARG_GetIntValue("algHeight");
                            stRgaAttr.stImgOut.u32VirStride = ARG_GetIntValue("algHeight");
                        }
                        else
                        {
                            stRgaAttr.stImgOut.u32Height    = mpp_vpss_GetAlgHeight();
                            stRgaAttr.stImgOut.u32VirStride = mpp_vpss_GetAlgHeight();
                        }
                    }
                    else
                    {
                        stRgaAttr.stImgOut.u32Width     = mpp_vpss_GetAlgWidth_90();
                        stRgaAttr.stImgOut.u32Height    = mpp_vpss_GetAlgHeight_90();
                        stRgaAttr.stImgOut.u32HorStride = mpp_vpss_GetAlgWidth_90();
                        stRgaAttr.stImgOut.u32VirStride = mpp_vpss_GetAlgHeight_90();
                    }
                    print_level(SV_INFO, "alg w: %d, h: %d\n", stRgaAttr.stImgOut.u32Width, stRgaAttr.stImgOut.u32Height);
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;

                    m_stVpssInfo.stVpssAlgInfo.u32Width = stRgaAttr.stImgOut.u32Width;
                    m_stVpssInfo.stVpssAlgInfo.u32Height = stRgaAttr.stImgOut.u32Height;
                }
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 1;
                break;
            default:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_NV12;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
        }

        print_level(SV_INFO, "[%d]\n", i);
        printf_RgaAttr(stRgaAttr);

        s32Ret = RK_MPI_RGA_SetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }
        print_level(SV_INFO, "[%d] flip:%d, rotation:%d\n", i, stRgaAttr.enFlip, stRgaAttr.u16Rotaion);
    }
    m_stVpssInfo.enRotateAngle = enAngle;

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 设置通道是否启动低延时
 * 输入参数: s32Chn --- VPSS通道号
             bLowDelay --- 是否启动低延时
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_SetChnLowDelay(sint32 s32Chn, SV_BOOL bLowDelay)
{
#if 0
    sint32 s32Ret = 0;
    VPSS_GRP VpssGrp = 0;
    VPSS_CHN VpssChn = 0;
    VPSS_LOW_DELAY_INFO_S stLowDelayInfo = {0};

    if (s32Chn < 0 || s32Chn > 2)
    {
        return ERR_INVALID_CHNID;
    }

    VpssChn = s32Chn;
    s32Ret = HI_MPI_VPSS_GetLowDelayAttr(VpssGrp, VpssChn, &stLowDelayInfo);
    if (HI_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VPSS_GetLowDelayAttr failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    print_level(SV_WARN, "stLowDelayInfo:bEnable[%d] u32LineCnt[%d]\n", stLowDelayInfo.bEnable, stLowDelayInfo.u32LineCnt);

    stLowDelayInfo.bEnable = bLowDelay;
    stLowDelayInfo.u32LineCnt = 16;
    s32Ret = HI_MPI_VPSS_SetLowDelayAttr(VpssGrp, VpssChn, &stLowDelayInfo);
    if (HI_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "HI_MPI_VPSS_SetLowDelayAttr failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 获取VPSS通道数据
 * 输入参数: s32Chn     --- 视频源通道号
             s32VpssChn --- VPSS通道号 [0, MPP_VPSS_CHN_BUTT)
             ppvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
extern sint32 mpp_vpss_GetFrame(sint32 s32Chn, sint32 s32VpssChn, void **ppvBuf)
{
    sint32 s32Ret = 0;
    void *szMB;
    void *pbmp;
    MB_IMAGE_INFO_S image_info;
    sint32 rchannel = 0;

    if(ppvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    //if (s32Chn >= MPP_VPSS_CHN_BUTT)
    //{
    //    return ERR_ILLEGAL_PARAM;
    //}

    rchannel = s32Chn * MPP_VPSS_CHN_BUTT + s32VpssChn;
    //szMB = RK_MPI_SYS_GetMediaBuffer(RK_ID_RGA, rchannel, 200);
    szMB = RK_MPI_SYS_GetMediaBuffer(RK_ID_RGA, rchannel, 500);
    if (szMB == RK_NULL)
    {
        print_level(SV_ERROR, "RK_MPI_SYS_GetMediaBuffer [%d %d] fail\n", s32Chn, s32VpssChn);
        return SV_FAILURE;
    }

    s32Ret = RK_MPI_MB_GetImageInfo(szMB, &image_info);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_MB_GetImageInfo fail! [err=%d]\n", s32Ret);
        RK_MPI_MB_ReleaseBuffer(szMB);
        return SV_FAILURE;
    }

    pbmp = RK_MPI_MB_GetPtr(szMB);
    if(pbmp == NULL)
    {
        print_level(SV_ERROR, "RK_MPI_MB_GetPtr fail\n");
        return SV_FAILURE;
    }

    if (s32VpssChn == MPP_VPSS_CHN_ALG)
    {
        goto exit;
    }

#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
    if(s32VpssChn == MPP_VPSS_CHN_PRI)
    {
        m_stVpssInfo.pfBufCallback(s32Chn, RK_MPI_MB_GetPtr(szMB), image_info.u32Width, image_info.u32Height);
    }
#endif

    s32Ret = mpp_vosd_internal_callback(s32Chn, s32VpssChn, pbmp, image_info.u32Width, image_info.u32Height);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_WARN, "mpp_vosd_callback fail\n");
    }

    s32Ret = mpp_vosd_external_callback(s32Chn, s32VpssChn, pbmp, image_info.u32Width, image_info.u32Height);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_WARN, "mpp_vosd_callback fail\n");
    }

    RK_MPI_MB_BeginCPUAccess(szMB, RK_FALSE);
    RK_MPI_MB_EndCPUAccess(szMB, RK_FALSE);

#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_DMS31V2)
    if(s32VpssChn == MPP_VPSS_CHN_PRI)
    {
        m_stVpssInfo.pfYuvCallback(s32Chn, RK_MPI_MB_GetPtr(szMB), RK_MPI_MB_GetSize(szMB));
    }
    if(s32VpssChn == MPP_VPSS_CHN_EXT)
    {
        m_stVpssInfo.pfRGBCallback(s32Chn, RK_MPI_MB_GetPtr(szMB), RK_MPI_MB_GetSize(szMB));
    }
#endif

exit:
    *ppvBuf = szMB;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 释放VPSS通道数据
 * 输入参数: s32Chn --- 编码通道号 [0, MPP_VPSS_CHN_BUTT)
             ppvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
 sint32 mpp_vpss_ReleaseFrame(void **ppvBuf)
{
    sint32 s32Ret = 0;
    void *szMB;
    if(ppvBuf == NULL)
    {
        return SV_SUCCESS;
    }

    if(*ppvBuf == NULL)
    {
        return SV_SUCCESS;
    }

    s32Ret = RK_MPI_MB_ReleaseBuffer(*ppvBuf);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_MB_ReleaseBuffer failed. [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    *ppvBuf = NULL;
    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 获取通道一张灰阶图
 * 输入参数: s32Chn --- VPSS通道号
 * 输出参数: ppvBuf --- 数据缓存指针
             pu32Width --- 画面宽度
             pu32Height --- 画面高度
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 读取完数据后需要调用 mpp_vpss_ReleaseChnGrayFrame 释放数据
 *****************************************************************************/
sint32 mpp_vpss_GetChnGrayFrame(sint32 s32Chn, sint32 s32VpssChn, void **ppvBuf, uint32 *pu32Width, uint32 *pu32Height)
{
    sint32 s32Ret = 0;
    sint32 s32GetFrameMilliSec = 2000;
    RGA_ATTR_S stChnAttr;
    sint32 rchannel = 0;

    if (s32VpssChn >= 2)
    {
        return ERR_ILLEGAL_PARAM;
    }

    rchannel = s32Chn * MPP_CHN_BUTT; + s32VpssChn;
    s32Ret = RK_MPI_RGA_GetChnAttr(rchannel, &stChnAttr);
    if (s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr failed!\n");
        return SV_FAILURE;
    }

    stChnAttr.bEnBufPool = RK_TRUE;
    stChnAttr.u16BufPoolCnt = 2;
    //s32Ret = RK_MPI_RGA_SetChnAttr(s32Chn, &stChnAttr) ;
    if (s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_RGA_SetChnAttr failed!\n");
        return SV_FAILURE;
    }

    stRgaMb[s32Chn] = RK_MPI_SYS_GetMediaBuffer(RK_ID_RGA, rchannel, -1);
    if (s32Ret != RK_NULL)
    {
        print_level(SV_ERROR, "RK_MPI_SYS_GetMediaBuffer failed. [err=%#x]\n", stRgaMb);
        return SV_FAILURE;
    }

    MB_IMAGE_INFO_S stImageInfo = {0};
    s32Ret = RK_MPI_MB_GetImageInfo(stRgaMb[s32Chn], &stImageInfo);
    if (s32Ret != RK_NULL)
    {
        print_level(SV_ERROR, "RK_MPI_MB_GetImageInfo failed. [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    *ppvBuf = RK_MPI_MB_GetPtr(stRgaMb[s32Chn]);
    *pu32Width = stImageInfo.u32Width;
    *pu32Height = stImageInfo.u32Height;
    print_level(SV_INFO, "pvBuf:0x%x, width:%d, height:%d\n", *ppvBuf, *pu32Width, *pu32Height);

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 释放灰阶图数据
 * 输入参数: s32Chn --- VPSS通道号
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vpss_ReleaseChnGrayFrame(sint32 s32Chn, sint32 s32VpssChn)
{
    sint32 s32Ret = 0;

    if (s32VpssChn >= 2)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if (stRgaMb[s32Chn] == RK_NULL)
    {
        return ERR_BUF_EMPTY;
    }

    s32Ret = RK_MPI_MB_ReleaseBuffer(stRgaMb[s32Chn]);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_MB_ReleaseBuffer failed. [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    stRgaMb[s32Chn] = RK_NULL;
    return SV_SUCCESS;
}

static sint32 mpp_vpss_CreatCompoundVB(MPP_VPSS_DUMP_MEMBUF_S *pstVpssMem)
{
#if 0
    sint32 s32Times = 30;
    VB_POOL_CONFIG_S stVbPoolCfg = {0};
    static VB_POOL vb_hPool = VB_INVALID_POOLID;

    if(pstVpssMem == NULL)
    {
        return ERR_NULL_PTR;
    }

    if(pstVpssMem->u32MemSize <= 0)
    {
        return ERR_ILLEGAL_PARAM;
    }

    stVbPoolCfg.u64BlkSize  = pstVpssMem->u32MemSize;
    stVbPoolCfg.u32BlkCnt   = 1;
    stVbPoolCfg.enRemapMode = VB_REMAP_MODE_NONE;
    vb_hPool   = HI_MPI_VB_CreatePool(&stVbPoolCfg);
    if (vb_hPool == VB_INVALID_POOLID)
    {
        print_level(SV_ERROR, "HI_MPI_VB_CreatePool BlkSize = %d failed! \n", pstVpssMem->u32MemSize);
        HI_MPI_VB_DestroyPool(vb_hPool);
        return SV_FAILURE;
    }

    pstVpssMem->hPool = vb_hPool;
    print_level(SV_INFO, "HI_MPI_VB_CreatePool:id:%d BlkSize:%d\n", vb_hPool, pstVpssMem->u32MemSize);

    while ((pstVpssMem->hBlock = HI_MPI_VB_GetBlock(pstVpssMem->hPool, pstVpssMem->u32MemSize, HI_NULL)) == VB_INVALID_HANDLE)
    {
        if(s32Times-- <= 0)
        {
            print_level(SV_ERROR, "HI_MPI_VB_GetBlock failed!\n");
            break;
        }
        usleep(40000);
    }

    pstVpssMem->u64PhyAddr = HI_MPI_VB_Handle2PhysAddr(pstVpssMem->hBlock);
    pstVpssMem->u64VirAddr = (HI_UL)HI_MPI_SYS_Mmap(pstVpssMem->u64PhyAddr, pstVpssMem->u32MemSize);
    if(pstVpssMem->u64VirAddr == 0)
    {
        print_level(SV_ERROR, "HI_MPI_SYS_Mmap failed\n");
        return SV_FAILURE;
    }

    pstVpssMem->bCreated = SV_TRUE;
#endif
    return SV_SUCCESS;
}

static sint32 mpp_vpss_ReleaseCompoundVB(void)
{
#if 0
    sint32 s32Ret = -1;
    uint32 i = 0;
    uint32 u32ErrCnt = 0;

    for(i = 0; i < 3; i++)
    {
        if (0 != stVpssMem[i].u64VirAddr)
        {
            HI_MPI_SYS_Munmap((void*)(HI_UL)stVpssMem[i].u64VirAddr, stVpssMem[i].u32MemSize);
            stVpssMem[i].bCreated = SV_FALSE;
            stVpssMem[i].u64PhyAddr = 0;
            stVpssMem[i].u64VirAddr = 0;
        }

        s32Ret = HI_MPI_VB_ReleaseBlock(stVpssMem[i].hBlock);
        if (HI_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "HI_MPI_VB_ReleaseBlock failed with %#x!\n", s32Ret);
            return SV_FAILURE;
        }

        u32ErrCnt = 0;
        while((s32Ret = HI_MPI_VB_DestroyPool(stVpssMem[i].hPool)) != HI_SUCCESS)
        {
            usleep(5000);
            if(u32ErrCnt++ > 10)
            {
                print_level(SV_ERROR, "HI_MPI_VB_DestroyPool failed![%#x]\n", s32Ret);
                break;
            }
        }
    }
#endif
    return SV_SUCCESS;
}

#if 0

static sint32 mpp_vpss_VGSSend(VIDEO_FRAME_INFO_S *pstFrameIn, VIDEO_FRAME_INFO_S *pstFrameOut)
{

    sint32 s32Ret = -1;
    VGS_TASK_ATTR_S stTask;
    VGS_HANDLE hHandle = -1;

    s32Ret = HI_MPI_VGS_BeginJob(&hHandle);
    if (s32Ret != HI_SUCCESS)
    {
        printf("HI_MPI_VGS_BeginJob failed\n");
        hHandle = -1;
        return s32Ret;
    }

    memcpy(&stTask.stImgIn, pstFrameIn, sizeof(VIDEO_FRAME_INFO_S));
    memcpy(&stTask.stImgOut , pstFrameOut, sizeof(VIDEO_FRAME_INFO_S));
    s32Ret = HI_MPI_VGS_AddScaleTask(hHandle, &stTask, VGS_SCLCOEF_TAP2);
    if (s32Ret != HI_SUCCESS)
    {
        printf("HI_MPI_VGS_AddScaleTask failed\n");
        return s32Ret;
    }

    s32Ret = HI_MPI_VGS_EndJob(hHandle);
    if (s32Ret != HI_SUCCESS)
    {
        printf("HI_MPI_VGS_EndJob failed\n");
        return s32Ret;
    }

    hHandle = -1;

    return SV_SUCCESS;
}
#endif

#if 0
static sint32 mpp_vpss_CompoundFrame(VIDEO_FRAME_INFO_S* pVBufIn, VIDEO_FRAME_INFO_S* pVBufOut, SV_SIZE_S stPriVencSize)
{
    sint32 s32Ret = -1;
    uint32 u32Size = 0;
    uint32 i = 0, j = 0, k = 0, l = 0, t = 0;
    char* pMemContent;
    uint64 phy_addr;
    uint32 u32UvHeight = 0;/*When the storage format is a planar format, this variable is used to keep the height of the UV component */
    PIXEL_FORMAT_E  enPixelFormat;
    VIDEO_FRAME_S *pVBuf[2] = {NULL, NULL};
    char *pUserPageAddr[2] = {HI_NULL, HI_NULL};
    char *pSaveTmp = NULL;
    VIDEO_FRAME_INFO_S stVBufDEI = {0};
    uint32 u32SizeTmp = 0;

    if(pVBufIn == NULL || pVBufOut == NULL)
    {
        return ERR_NULL_PTR;
    }

    //print_level(SV_WARN, "stPriVencSize u32Width:%d u32Height:%d\n", stPriVencSize.u32Width , stPriVencSize.u32Height);

    enPixelFormat = pVBufIn[0].stVFrame.enPixelFormat;
    pVBuf[0] = &pVBufIn[0].stVFrame;
    pVBuf[1] = &pVBufIn[1].stVFrame;

    if (PIXEL_FORMAT_YVU_SEMIPLANAR_420 == enPixelFormat || PIXEL_FORMAT_YUV_SEMIPLANAR_420 == enPixelFormat)
    {
        u32Size = (pVBuf[0]->u32Stride[0]) * (pVBuf[0]->u32Height) * 3 >> 1;//size of half frame
        u32UvHeight = pVBuf[0]->u32Height >> 1;
    }
    else if (PIXEL_FORMAT_YVU_SEMIPLANAR_422 == enPixelFormat || PIXEL_FORMAT_YUV_SEMIPLANAR_422 == enPixelFormat)
    {
        u32Size = (pVBuf[0]->u32Stride[0]) * (pVBuf[0]->u32Height) * 2;
        u32UvHeight = pVBuf[0]->u32Height;
    }
    else if (PIXEL_FORMAT_YUV_400 == enPixelFormat)
    {
        u32Size = (pVBuf[0]->u32Stride[0]) * (pVBuf[0]->u32Height);
        u32UvHeight = pVBuf[0]->u32Height;
    }

    /* Creat memery buf for DEI/VGS venc/VGS jpeg */
    for(i = 0; i < 3; i++)
    {
        if(stVpssMem[i].bCreated)
            continue;

        switch(i)
        {
            case 0:
                u32SizeTmp = u32Size * 2;
                break;
            case 1:
                u32SizeTmp = stPriVencSize.u32Width * stPriVencSize.u32Height * 3 >> 1;
                break;
            case 2:
                u32SizeTmp = 1920 * 1080 * 3 >> 1;
                break;
        }

        stVpssMem[i].u32MemSize = u32SizeTmp;
        s32Ret = mpp_vpss_CreatCompoundVB(&stVpssMem[i]);
        if(SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_vpss_CreatCompoundVB failed![%#x]\n", s32Ret);
            return s32Ret;
        }

    }

    /* Get dump chn ptr */
    for(i = 0; i < 2; i++)
    {
        phy_addr = pVBuf[i]->u64PhyAddr[0];
        pUserPageAddr[i] = (HI_CHAR*) HI_MPI_SYS_MmapCache(phy_addr, u32Size);
        if (HI_NULL == pUserPageAddr[i])
        {
            return;
        }
    }

    /* Construct stVBufDEI */
    memcpy(&stVBufDEI, pVBufIn, sizeof(VIDEO_FRAME_INFO_S));
    stVBufDEI.u32PoolId = stVpssMem[0].hPool;
    stVBufDEI.enModId = HI_ID_VPSS;
    stVBufDEI.stVFrame.u32Height *= 2;
    stVBufDEI.stVFrame.u64PhyAddr[0] = stVpssMem[0].u64PhyAddr;
    stVBufDEI.stVFrame.u64PhyAddr[1] = stVpssMem[0].u64PhyAddr + stVBufDEI.stVFrame.u32Stride[0] * stVBufDEI.stVFrame.u32Height;
    stVBufDEI.stVFrame.u64PhyAddr[2] = stVBufDEI.stVFrame.u64PhyAddr[1];
    stVBufDEI.stVFrame.u64VirAddr[0] = stVpssMem[0].u64VirAddr;
    stVBufDEI.stVFrame.u64VirAddr[1] = (HI_UL)stVBufDEI.stVFrame.u64VirAddr[0] + stVBufDEI.stVFrame.u32Stride[0] * stVBufDEI.stVFrame.u32Height;
    stVBufDEI.stVFrame.u64VirAddr[2] = stVBufDEI.stVFrame.u64VirAddr[1];
    stVBufDEI.stVFrame.u32TimeRef = pVBuf[0]->u32TimeRef;
    stVBufDEI.stVFrame.u64PTS = pVBuf[0]->u64PTS;

    //print_level(SV_INFO, "u32Width:%d u32Height:%d enField:%d u32HeaderStride:%d u32HeaderStride:%d u32HeaderStride:%d u32Stride[0]:%d u32Stride[1]:%d u32Stride[2]:%d u32TimeRef:%d u64PTS:%lld\n", pVBufOut->stVFrame.u32Width, pVBufOut->stVFrame.u32Height, \
        pVBufOut->stVFrame.enField, pVBufOut->stVFrame.u32HeaderStride[0], pVBufOut->stVFrame.u32HeaderStride[1], pVBufOut->stVFrame.u32HeaderStride[2], pVBufOut->stVFrame.u32Stride[0], pVBufOut->stVFrame.u32Stride[1], pVBufOut->stVFrame.u32Stride[2],\
        pVBufOut->stVFrame.u32TimeRef, pVBufOut->stVFrame.u64PTS);
    //print_level(SV_DEBUG, "u32PoolId:%d, enModId:%d, (%dx%d), enField:%d, enPixelFormat:%d, enVideoFormat:%d, enCompressMode:%d, enDynamicRange:%d, enColorGamut:%d\n u32HeaderStride:%d %d %d, u32Stride:%d %d %d, u64PhyAddr:%#x %#x %#x, u64VirAddr:%#x %#x %#x\n", \
                    stVBufDEI.u32PoolId, stVBufDEI.enModId, stVBufDEI.stVFrame.u32Width, stVBufDEI.stVFrame.u32Height, \
                    stVBufDEI.stVFrame.enField, stVBufDEI.stVFrame.enPixelFormat, stVBufDEI.stVFrame.enVideoFormat, \
                    stVBufDEI.stVFrame.enCompressMode, stVBufDEI.stVFrame.enDynamicRange, stVBufDEI.stVFrame.enColorGamut, \
                    stVBufDEI.stVFrame.u32HeaderStride[0], stVBufDEI.stVFrame.u32HeaderStride[1], stVBufDEI.stVFrame.u32HeaderStride[2], \
                    stVBufDEI.stVFrame.u32Stride[0], stVBufDEI.stVFrame.u32Stride[1], stVBufDEI.stVFrame.u32Stride[2], \
                    (char*)(HI_UL)stVBufDEI.stVFrame.u64PhyAddr[0], (char*)(HI_UL)stVBufDEI.stVFrame.u64PhyAddr[1], (char*)(HI_UL)stVBufDEI.stVFrame.u64PhyAddr[2], \
                    (char*)(HI_UL)stVBufDEI.stVFrame.u64VirAddr[0], (char*)(HI_UL)stVBufDEI.stVFrame.u64VirAddr[1], (char*)(HI_UL)stVBufDEI.stVFrame.u64VirAddr[2]);

    /* DEI */
    pMemContent = (char*)(HI_UL)stVpssMem[0].u64VirAddr;

    #if 0 //时间滤波(场间内插)
    i = 0;
    while(i++ < stVBufDEI.stVFrame.u32Height * 3 >> 1)
    {
        if(i % 2 == 0)
            pSaveTmp = pUserPageAddr[0] + pVBuf[0]->u32Stride[0] * j++;
        else
            pSaveTmp = pUserPageAddr[1] + pVBuf[1]->u32Stride[0] * k++;

        memcpy(pMemContent, pSaveTmp, stVBufDEI.stVFrame.u32Stride[0]);
        pMemContent += stVBufDEI.stVFrame.u32Stride[0];
    }
    #endif

    #if 0 //空间滤波(场内插值)
    char (*pSaveTest1)[1920], (*pSaveTest2)[1920];
    pSaveTest1 = pUserPageAddr[0];
    pSaveTest2 = pUserPageAddr[1];

    i = 0;
    while(i < stVBufDEI.stVFrame.u32Height * 3 >> 1)
    {
        if(i % 2 == 0)
            memcpy(pMemContent, pSaveTest2, stVBufDEI.stVFrame.u32Stride[0]);
        else
            memcpy(pMemContent, pSaveTest2++, stVBufDEI.stVFrame.u32Stride[0]);

        pMemContent += stVBufDEI.stVFrame.u32Stride[0];
        i++;
    }
    #endif

    #if 1 //边缘线平均算法ELA(Edge based Line Average)
    //问题记录：ELA算法未封装成函数时CPU使用率大概为30%, 但是封装成函数后CPU使用率为90%，原因不清楚
    //参考文献：Deinterlacing method based on edge direction refinement using weighted maximum frequent filter
    char *poddfield = pUserPageAddr[0], *pevenfield = pUserPageAddr[1];                         //奇场、偶场数据
    int Height = (int)stVBufDEI.stVFrame.u32Height,Width = (int)stVBufDEI.stVFrame.u32Width;    //图片宽度和高度
    char (*pSaveTest1)[1920], (*pSaveTest2)[1920];
    char *pRealMemContent;
    char *pre_PSaveTest, *now_PSaveTest;    //前场数据
    int stride = 2;                         //窗口步长
    int temp_sub, min_sub, optim_k=0;
    pSaveTest1 = poddfield;
    pSaveTest2 = pevenfield;
    pRealMemContent = pMemContent;

    i=0;
    // 过滤明亮度
    while(i < Height-2)
    {
        pre_PSaveTest = pSaveTest1;
        now_PSaveTest = pSaveTest2;

        for(j=0;j<stride;j++)
        {
            pRealMemContent[j] = (pre_PSaveTest[j] + now_PSaveTest[j])>>1;
        }
        for(j=stride;j<Width-stride+1;j++)
        {
            min_sub = 255;
            for(k=-stride;k<=stride;k++)
            {
                temp_sub = abs(now_PSaveTest[j+k]-pre_PSaveTest[j-k]);
                if(temp_sub < min_sub)
                {
                    min_sub = temp_sub;
                    optim_k = k;
                }
            }
            pRealMemContent[j] = (pre_PSaveTest[j-optim_k] + now_PSaveTest[j+optim_k])>>1;
        }
        for(j=Width-stride+1;j<Width;j++)
        {
            pRealMemContent[j] = (pre_PSaveTest[j] + now_PSaveTest[j])>>1;
        }

        if(i%2==0)
        {
            pSaveTest1 ++;
        }
        else
        {
            pSaveTest2 ++;
        }

        pRealMemContent += Width;
        i++;
    }
    //拷贝色度
    while(i < Height * 3 >> 1)
    {
        if(i%2==0)
        {
            memcpy(pRealMemContent, pSaveTest1, Width);
            pSaveTest1 ++;
        }
        else
        {
            memcpy(pRealMemContent, pSaveTest2, Width);
            pSaveTest2 ++;
        }
        pRealMemContent += Width;
        i++;
    }
    #endif

    for(i = 0; i < 2; i++)
    {
        /* Construct pVBufOut */
        memcpy(&pVBufOut[i], &stVBufDEI, sizeof(VIDEO_FRAME_INFO_S));
        pVBufOut[i].u32PoolId = stVpssMem[i+1].hPool;
        pVBufOut[i].enModId = HI_ID_VGS;
        pVBufOut[i].stVFrame.u32Width = (i == 0) ? stPriVencSize.u32Width : 1920;
        pVBufOut[i].stVFrame.u32Height = (i == 0) ? stPriVencSize.u32Height : 1080;
        pVBufOut[i].stVFrame.u32Stride[0] = pVBufOut[i].stVFrame.u32Width;
        pVBufOut[i].stVFrame.u32Stride[1] = pVBufOut[i].stVFrame.u32Width;
        pVBufOut[i].stVFrame.u32Stride[2] = pVBufOut[i].stVFrame.u32Width;
        pVBufOut[i].stVFrame.u64PhyAddr[0] = stVpssMem[i+1].u64PhyAddr;
        pVBufOut[i].stVFrame.u64PhyAddr[1] = stVpssMem[i+1].u64PhyAddr + pVBufOut[i].stVFrame.u32Stride[0] * pVBufOut[i].stVFrame.u32Height;
        pVBufOut[i].stVFrame.u64PhyAddr[2] = pVBufOut[i].stVFrame.u64PhyAddr[1];
        pVBufOut[i].stVFrame.u64VirAddr[0] = stVpssMem[i+1].u64VirAddr;
        pVBufOut[i].stVFrame.u64VirAddr[1] = (HI_UL)pVBufOut[i].stVFrame.u64VirAddr[0] + pVBufOut[i].stVFrame.u32Stride[0] * pVBufOut[i].stVFrame.u32Height;
        pVBufOut[i].stVFrame.u64VirAddr[2] = pVBufOut[i].stVFrame.u64VirAddr[1];

        /* VGS sned */
        s32Ret = mpp_vpss_VGSSend(&stVBufDEI, &pVBufOut[i]);
        if(SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_vpss_VGSSend failed![%#x]\n", s32Ret);
        }

        //print_level(SV_DEBUG, "u32PoolId:%d, enModId:%d, (%dx%d), enField:%d, enPixelFormat:%d, enVideoFormat:%d, enCompressMode:%d, enDynamicRange:%d, enColorGamut:%d\n u32HeaderStride:%d %d %d, u32Stride:%d %d %d, u64PhyAddr:%#x %#x %#x, u64VirAddr:%#x %#x %#x\n", \
                    pVBufOut[i].u32PoolId, pVBufOut[i].enModId, pVBufOut[i].stVFrame.u32Width, pVBufOut[i].stVFrame.u32Height, \
                    pVBufOut[i].stVFrame.enField, pVBufOut[i].stVFrame.enPixelFormat, pVBufOut[i].stVFrame.enVideoFormat, \
                    pVBufOut[i].stVFrame.enCompressMode, pVBufOut[i].stVFrame.enDynamicRange, pVBufOut[i].stVFrame.enColorGamut, \
                    pVBufOut[i].stVFrame.u32HeaderStride[0], pVBufOut[i].stVFrame.u32HeaderStride[1], pVBufOut[i].stVFrame.u32HeaderStride[2], \
                    pVBufOut[i].stVFrame.u32Stride[0], pVBufOut[i].stVFrame.u32Stride[1], pVBufOut[i].stVFrame.u32Stride[2], \
                    (char*)(HI_UL)pVBufOut[i].stVFrame.u64PhyAddr[0], (char*)(HI_UL)pVBufOut[i].stVFrame.u64PhyAddr[1], (char*)(HI_UL)pVBufOut[i].stVFrame.u64PhyAddr[2], \
                    (char*)(HI_UL)pVBufOut[i].stVFrame.u64VirAddr[0], (char*)(HI_UL)pVBufOut[i].stVFrame.u64VirAddr[1], (char*)(HI_UL)pVBufOut[i].stVFrame.u64VirAddr[2]);
    }

    //print_level(SV_INFO, "u32Width:%d u32Height:%d enField:%d u32HeaderStride:%d u32HeaderStride:%d u32HeaderStride:%d u32Stride[0]:%d u32Stride[1]:%d u32Stride[2]:%d u32TimeRef:%d u64PTS:%lld\n", pVBufOut->stVFrame.u32Width, pVBufOut->stVFrame.u32Height, \
        pVBufOut[i].stVFrame.enField, pVBufOut[i].stVFrame.u32HeaderStride[0], pVBufOut[i].stVFrame.u32HeaderStride[1], pVBufOut[i].stVFrame.u32HeaderStride[2], pVBufOut[i].stVFrame.u32Stride[0], pVBufOut[i].stVFrame.u32Stride[1], pVBufOut[i].stVFrame.u32Stride[2],\
        pVBufOut[i].stVFrame.u32TimeRef, pVBufOut[i].stVFrame.u64PTS);

    /* Munmap */
    for(i = 0; i < 2; i++)
    {
        HI_MPI_SYS_Munmap(pUserPageAddr[i], u32Size);
        pUserPageAddr[i] = HI_NULL;
    }

    return SV_SUCCESS;
}
#endif

static void *mpp_vpss_GetSDFrameBody(void *pvArg)
{
#if 0
    HI_S32 s32Ret = 0;
    FILE *pfd = NULL;
    VPSS_CHN_ATTR_S stChnAttr;
    VIDEO_FRAME_INFO_S stVideoFrame[2] = {0};
    VIDEO_FRAME_INFO_S stVideoCompound[2] = {0};
    sint32 s32Times = 50, s32MilliSec = 10, i = 0;
    sint32 s32GrpId = 0, s32Chn = 0;
    HI_U64 pu64PhyAddr = 0;
    HI_U64 pVirAddr = 0;
    MPP_VPSS_DEI_S *pstVpssDEI = (MPP_VPSS_DEI_S*)pvArg;

    s32Ret = prctl(PR_SET_NAME, "mpp_vpss_GetSDFrameBody");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    s32Ret = HI_MPI_VPSS_GetChnAttr(s32GrpId, s32Chn, &stChnAttr);
    if (s32Ret != HI_SUCCESS)
    {
        print_level(SV_ERROR, "HI_MPI_VPSS_GetChnAttr failed!\n");
        return;
    }
    stChnAttr.u32Depth = 2;
    s32Ret = HI_MPI_VPSS_SetChnAttr(s32GrpId, s32Chn, &stChnAttr) ;
    if (s32Ret != HI_SUCCESS)
    {
        print_level(SV_ERROR, "HI_MPI_VPSS_SetChnAttr failed!\n");
        return;
    }

    /* Wait for reset venc size(mpp_venc_RenewJpegSize) */
    sleep_ms(150);

    while(pstVpssDEI->bRunning)
    {
        s32Times = 50;
        for(i = 0; i < 2; i++)
        {
            while (HI_MPI_VPSS_GetChnFrame(s32GrpId, s32Chn, &stVideoFrame[i], s32MilliSec) != HI_SUCCESS)
            {
                s32Times--;
                if (0 >= s32Times)
                {
                    print_level(SV_ERROR, "HI_MPI_VPSS_GetChnFrame:get frame error for 10 times, now exit !!!\n");
                    return SV_FAILURE;
                }
                usleep(40000);
            }
        }

        s32Ret = mpp_vpss_CompoundFrame(&stVideoFrame, &stVideoCompound, pstVpssDEI->stPriVencSize);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp_vpss_CompoundFrame failed!!!\n");
            return SV_FAILURE;
        }

        //print_level(SV_DEBUG, "u32PoolId:%d, enModId:%d, (%dx%d), enField:%d, enPixelFormat:%d, enVideoFormat:%d, enCompressMode:%d, enDynamicRange:%d, enColorGamut:%d\n u32HeaderStride:%d %d %d, u32Stride:%d %d %d, u64PhyAddr:%#x %#x %#x, u64VirAddr:%#x %#x %#x u32TimeRef:%d u64PTS:%lld\n", \
                        stVideoCompound.u32PoolId, stVideoCompound.enModId, stVideoCompound.stVFrame.u32Width, stVideoCompound.stVFrame.u32Height, \
                        stVideoCompound.stVFrame.enField, stVideoCompound.stVFrame.enPixelFormat, stVideoCompound.stVFrame.enVideoFormat, \
                        stVideoCompound.stVFrame.enCompressMode, stVideoCompound.stVFrame.enDynamicRange, stVideoCompound.stVFrame.enColorGamut, \
                        stVideoCompound.stVFrame.u32HeaderStride[0], stVideoCompound.stVFrame.u32HeaderStride[1], stVideoCompound.stVFrame.u32HeaderStride[2], \
                        stVideoCompound.stVFrame.u32Stride[0], stVideoCompound.stVFrame.u32Stride[1], stVideoCompound.stVFrame.u32Stride[2], \
                        (char*)(HI_UL)stVideoCompound.stVFrame.u64PhyAddr[0], (char*)(HI_UL)stVideoCompound.stVFrame.u64PhyAddr[1], (char*)(HI_UL)stVideoCompound.stVFrame.u64PhyAddr[2], \
                        (char*)(HI_UL)stVideoCompound.stVFrame.u64VirAddr[0], (char*)(HI_UL)stVideoCompound.stVFrame.u64VirAddr[1], (char*)(HI_UL)stVideoCompound.stVFrame.u64VirAddr[2], \
                        stVideoCompound.stVFrame.u32TimeRef, stVideoCompound.stVFrame.u64PTS);

        /* send compound frame to venc */
        s32Ret = HI_MPI_VENC_SendFrame(0, &stVideoCompound[0], s32MilliSec);
        if(s32Ret != HI_SUCCESS)
        {
            print_level(SV_WARN, "HI_MPI_VENC_SendFrame failed with %#x!\n", s32Ret);
        }

        s32Ret = HI_MPI_VENC_SendFrame(2, &stVideoCompound[1], s32MilliSec);
        if(s32Ret != HI_SUCCESS)
        {
            print_level(SV_WARN, "HI_MPI_VENC_SendFrame failed with %#x!\n", s32Ret);
        }

        /* release frame after using */
        for(i = 0; i < 2; i++)
        {
            s32Ret = HI_MPI_VPSS_ReleaseChnFrame(s32GrpId, s32Chn, &stVideoFrame[i]);
            if (HI_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "HI_MPI_VPSS_ReleaseChnFrame failed with %#x!\n", s32Ret);
                return SV_FAILURE;
            }
        }

    }

    s32Ret = mpp_vpss_ReleaseCompoundVB();
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vpss_ReleaseCompoundVB failed!\n");
    }
#endif
    return NULL;
}

sint32 mpp_vpss_GetSDFrame_Start(void)
{
    sint32 s32Ret = 0;
    pthread_t thread = 0;
    struct sched_param stsched_param = {0};

    stVpssDEI.bRunning = SV_TRUE;

    s32Ret = pthread_create(&thread, NULL, mpp_vpss_GetSDFrameBody, &stVpssDEI);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VPSS_SD failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }

    stVpssDEI.u32DEITid = thread;
    return SV_SUCCESS;
}

sint32 mpp_vpss_GetSDFrame_Stop(void)
{
    sint32 s32Ret = 0;
    void * pvRetval = NULL;

    stVpssDEI.bRunning = SV_FALSE;
    s32Ret = pthread_join(stVpssDEI.u32DEITid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VENC failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}


sint32 mpp_vpss_RenewGrp(sint32 s32GrpId, VIDEO_MODE_EE newVideoMode, uint32 u32NewW, uint32 u32NewH)
{
    RK_S32 s32Ret = 0, i;
    RGA_CHN RgaChn;
    RGA_ATTR_S stRgaAttr = {0};

    if(s32GrpId >= MEDIA_MAX_CHN || s32GrpId < 0)
    {
        return ERR_ILLEGAL_PARAM;
    }
/*
    if(m_stVpssInfo.enVideoMode[s32GrpId] == newVideoMode)
    {
        return SV_SUCCESS;
    }
*/
    print_level(SV_INFO, "s32GrpId:%d\n", s32GrpId);

    for(i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {
        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[s32GrpId] == ALG_OFF)
            continue;

        RgaChn = i + s32GrpId * MPP_VPSS_CHN_BUTT;
        s32Ret = RK_MPI_RGA_GetChnAttr(RgaChn, &stRgaAttr);
        if (s32Ret != RK_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d %d] failed! [err=%d]\n", s32GrpId, i, s32Ret);
            return SV_FAILURE;
        }

        s32Ret = RK_MPI_RGA_DestroyChn(RgaChn);
        if (s32Ret != RK_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_DestroyChn[%d %d] failed! [err=%d]\n", s32GrpId, i, s32Ret);
            return SV_FAILURE;
        }

        stRgaAttr.stImgIn.imgType = IMAGE_TYPE_NV12;
        stRgaAttr.stImgIn.u32Height = u32NewH;
        stRgaAttr.stImgIn.u32Width = u32NewW;
        stRgaAttr.stImgIn.u32VirStride = u32NewH;
        stRgaAttr.stImgIn.u32HorStride = u32NewW;
        if(newVideoMode == VIDEO_MODE_PAL || newVideoMode == VIDEO_MODE_NTSC)
        {
            stRgaAttr.stImgIn.u32Height = u32NewH / 2;
        }

        switch(i)
        {
            case MPP_VPSS_CHN_VO:
                //stRgaAttr.stImgOut.u32Width
                //stRgaAttr.stImgOut.u32Height
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = MPP_VPSS_TMP_FORMAT;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            case MPP_VPSS_CHN_ALG:
                if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_DMS)
                {
                    //stRgaAttr.stImgOut.u32Width
                    //stRgaAttr.stImgOut.u32Height
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                }
                else if(m_stVpssInfo.enAlgType[s32GrpId] == ALG_ADAS || m_stVpssInfo.enAlgType[s32GrpId] == ALG_PDS ||
                       m_stVpssInfo.enAlgType[s32GrpId] == ALG_APC)
                {
                    //stRgaAttr.stImgOut.u32Width
                    //stRgaAttr.stImgOut.u32Height
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }
                else if (m_stVpssInfo.enAlgType[s32GrpId] == ALG_ZOOM)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }

                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 1;
                break;
            default:
                //stRgaAttr.stImgOut.u32Width
                //stRgaAttr.stImgOut.u32Height
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
        }

        printf_RgaAttr(stRgaAttr);

        s32Ret = RK_MPI_RGA_CreateChn(RgaChn, &stRgaAttr);
        if (s32Ret != RK_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_RGA_CreateChn[%d %d] failed! [err=%d]\n", RgaChn, i, s32Ret);
            return SV_FAILURE;
        }
    }

    m_stVpssInfo.enVideoMode[s32GrpId] = newVideoMode;

    return SV_SUCCESS;
}

void mpp_vpss_SetPriVencSize(SV_SIZE_S stPriVencSize)
{
    stVpssDEI.stPriVencSize = stPriVencSize;
}

sint32 mpp_vpss_PictureStream_Enable()
{
    m_stVpssInfo.bPictureStream = SV_TRUE;
    return SV_SUCCESS;
}

sint32 mpp_vpss_PictureStream_Disable()
{
    m_stVpssInfo.bPictureStream = SV_FALSE;
    return SV_SUCCESS;
}

sint32 mpp_vpss_SetZoom(MEDIA_ZOOM_CFG *pstZoomCfg)
{
#if (BOARD == BOARD_HDW845V1)
    RK_S32 s32Ret = 0, i;
    RGA_CHN RgaChn;
    RGA_ATTR_S stRgaAttr = {0};
    sint32 s32ImgType = 0;
    float factor = 0.0;
    int wfactor = 0.0, hfactor = 0.0;

    if (NULL == pstZoomCfg)
    {
        return ERR_NULL_PTR;
    }
    factor = pstZoomCfg->fDigZoom;
    if (factor < 1.00 || factor > 5.00)
    {
        return SV_SUCCESS;
    }
    mpp_vpss_Interrupt(SV_TRUE);

    wfactor = 1920 / factor;
    hfactor = 1080 / factor;

    for(i = 0; i < MPP_VPSS_CHN_BUTT; i++)
    {
        if(i == MPP_VPSS_CHN_ALG && m_stVpssInfo.enAlgType[0] == ALG_OFF)
            continue;
        memset(&stRgaAttr, 0x00, sizeof(stRgaAttr));

        RgaChn = i + 0 * MPP_VPSS_CHN_BUTT;
        s32Ret = RK_MPI_RGA_GetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            mpp_vpss_Interrupt(SV_FALSE);
            return SV_FAILURE;
        }
        stRgaAttr.stImgIn.u32X = MPP_ALIGN((960 - wfactor / 2), 2);
        stRgaAttr.stImgIn.u32Y = MPP_ALIGN((540 - hfactor / 2), 2);
        stRgaAttr.stImgIn.u32Width = MPP_ALIGN(wfactor, 2);
        stRgaAttr.stImgIn.u32Height = MPP_ALIGN(hfactor, 2);
        stRgaAttr.stImgIn.u32HorStride = MPP_ALIGN(wfactor, 2);
        stRgaAttr.stImgIn.u32VirStride = MPP_ALIGN(hfactor, 2);
        stRgaAttr.stImgIn.imgType = IMAGE_TYPE_NV12;

        switch(i)
        {
            case MPP_VPSS_CHN_VO:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = MPP_VPSS_TMP_FORMAT;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
            case MPP_VPSS_CHN_ALG:
                if(m_stVpssInfo.enAlgType[0] == ALG_DMS)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_NV12;
                }
                else if(m_stVpssInfo.enAlgType[0] == ALG_ADAS || m_stVpssInfo.enAlgType[0] == ALG_PDS)
                {
                    stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                    stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                    stRgaAttr.stImgOut.imgType = IMAGE_TYPE_BGR888;
                }
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 1;
                break;
            default:
                stRgaAttr.stImgOut.u32HorStride = stRgaAttr.stImgOut.u32Width;
                stRgaAttr.stImgOut.u32VirStride = stRgaAttr.stImgOut.u32Height;
                stRgaAttr.stImgOut.imgType      = IMAGE_TYPE_NV12;
                stRgaAttr.bEnBufPool            = RK_TRUE;
                stRgaAttr.u16BufPoolCnt         = 3;
                break;
         }

        print_level(SV_INFO, "[%d]\n", i);
        printf_RgaAttr(stRgaAttr);

        s32Ret = RK_MPI_RGA_SetChnAttr(RgaChn, &stRgaAttr);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_INFO, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
            mpp_vpss_Interrupt(SV_FALSE);
            return SV_FAILURE;
        }
    }

    mpp_vpss_Interrupt(SV_FALSE);

#endif
    return SV_SUCCESS;
}

sint32 mpp_vpss_ResizeGrpInAttr(SV_BOOL bResizeVpssGrp, Video_Param_S *pstVpssGrpInAttr)
{
    sint32 s32Ret = 0, i = 0;
    RGA_ATTR_S stRgaAttr = {0};
	Video_Param_S stImgInAttr = {0};

	print_level(SV_INFO, "---start ResizeGrpInAttr---\n");
	stImgInAttr.width = pstVpssGrpInAttr->width;
	stImgInAttr.height = pstVpssGrpInAttr->height;

    if (bResizeVpssGrp)
    {
        for (i = 0; i < MPP_VPSS_CHN_BUTT; i++)
        {
#if (BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_DMS31V2)
            if (i == MPP_VPSS_CHN_VO)
                continue;
#endif
            s32Ret = RK_MPI_RGA_GetChnAttr(i, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
                continue;
            }

            stRgaAttr.stImgIn.u32Height = stImgInAttr.height;
            stRgaAttr.stImgIn.u32Width  = stImgInAttr.width;
            stRgaAttr.stImgIn.u32HorStride = stRgaAttr.stImgIn.u32Width;
            stRgaAttr.stImgIn.u32VirStride = stRgaAttr.stImgIn.u32Height;

            s32Ret = RK_MPI_RGA_SetChnAttr(i, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
                continue;
            }
        }
    }
    else
    {
        for (i = 0; i < MPP_VPSS_CHN_BUTT; i++)
        {
#if (BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_DMS31V2)
           if (i == MPP_VPSS_CHN_VO)
               continue;
#endif

            s32Ret = RK_MPI_RGA_GetChnAttr(i, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_GetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
                continue;
            }
            if(BOARD_GetVersion() == BOARD_ADA47V1_V1)
            {
                stRgaAttr.stImgIn.u32Width = 3840;
                stRgaAttr.stImgIn.u32Height = 2160;
            }
            else if (SEN_TYPE_OV9281 == m_stVpssInfo.enSenChipType)
            {
                stRgaAttr.stImgIn.u32Width = 1280;
                stRgaAttr.stImgIn.u32Height = 800;
            }
            else
            {
                stRgaAttr.stImgIn.u32Width = 1920;
                stRgaAttr.stImgIn.u32Height = 1080;
            }
            stRgaAttr.stImgIn.u32HorStride = stRgaAttr.stImgIn.u32Width;
            stRgaAttr.stImgIn.u32VirStride = stRgaAttr.stImgIn.u32Height;

            //print_level(SV_INFO, "w=%d, h=%d---[i]=%d----------------\n", stRgaAttr.stImgIn.u32Width, stRgaAttr.stImgIn.u32Height, i);
            s32Ret = RK_MPI_RGA_SetChnAttr(i, &stRgaAttr);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "RK_MPI_RGA_SetChnAttr[%d] failed! [err=%d]\n", i, s32Ret);
                continue;
            }
        }
    }
    return SV_SUCCESS;
}

