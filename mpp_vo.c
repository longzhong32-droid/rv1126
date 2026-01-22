/******************************************************************************
Copyright (C) 2017-2019 广州敏视数码科技有限公司版权所有.

文件名：mpp_vpss.c

作者: 许家铭    版本: v1.0.0(初始版本号)   日期: 2017-11-22

文件功能描述: 封装海思MPP视频处理子系统模块功能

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
#include "board.h"

#include "rkmedia_api.h"
#include "mpp_vo.h"
#include "mpp_vosd.h"

#include "media.h"

#include "libdrm/xf86drm.h"
#include "libdrm/xf86drmMode.h"
#include "libdrm/drm/drm_fourcc.h"

#include <fcntl.h>
#include <unistd.h>
#include "libdrm/drm/drm_mode.h"
#include <sys/mman.h>
#include "mpp_com.h"
#include <sys/time.h>
#include "mpp_gui.h"
#include "common_inc/rga/RgaApi.h"  // Add RGA header
#include "common_inc/rga/drmrga.h"   // Add RGA DRM header
#include "im2d.h"
#include "RgaUtils.h"
#include "rga.h"
#include <time.h>
#include "rkmedia_api.h"

#include "config.h"

#define max(x, y) ((x) > (y) ? (x) : (y))
#define min(x, y) ((x) < (y) ? (x) : (y))

#if((BOARD == BOARD_ADA47V1) || (BOARD == BOARD_ADA900V1))
#define MPP_VO_TMP_FORMAT DRM_FORMAT_BGR565
#else
#define MPP_VO_TMP_FORMAT DRM_FORMAT_NV12
#endif

#define DRM_FB_OVERLAY_NUM 3    //叠加图层，用于显示YUV格式视频图层
#define DRM_FB_PRIMARY_NUM 2    //主要图层，通常仅支持RGB格式的简单图层(两个buffer,一个为720P,另一个为1080P)
#define MPP_VO_OVERLAY_FORMAT MPP_VO_TMP_FORMAT
#define MPP_VO_PRIMARY_FORMAT DRM_FORMAT_ARGB8888

/* 行人检测红黄绿区域绘制 */
typedef struct tagMppVoPrimaryGui_S
{
    SPLIT_MODE enSplitMode;    /* 分屏布局模式 */
    VALG_EXTERN_S stAlgExtern[MEDIA_CHNNUM];    /* 对于的VO通道算法扩展配置 */
    SV_BOOL bUpdate;    /* 更新状态 */
} MPP_VO_PRIMARY_GUI_S;

typedef struct tagFbInfo_S
{
    uint32 u32Pitch;
    uint32 u32Handle;
    uint32 u32Size;
    uint32 u32Id;       //FB id
    uint32 u32Width;
    uint32 u32Height;
    uint8* u8Vaddr;
} MPP_VO_FB_INFO_S;

typedef struct tagPlaneProperty_S
{
    uint32 u32propertyType;
    uint32 u32propertyCrtcId;
    uint32 u32propertyFbId;
    uint32 u32propertyCrtcX;
    uint32 u32propertyCrtcY;
    uint32 u32propertyCrtcW;
    uint32 u32propertyCrtcH;
    uint32 u32propertySrcX;
    uint32 u32propertySrcY;
    uint32 u32propertySrcW;
    uint32 u32propertySrcH;
    uint32 u32propertyZpos;
} MPP_VO_PLANE_PROPERTY_S;

typedef struct tagVoDrmInfo_S
{
    uint32              u32CrtcId;                                  /* RDisplay 控制器ID */
    uint32              u32ConnId;                                  /* R连接器 ID */
    uint32              u32PlaneOverlayId;                          /* R硬件图层 ID */
    uint32              u32PlanePrimaryId;                          /* R硬件图层 ID */
    uint32              u32FbOverlayUsed;                           /* 正在使用的FB */
    uint32              u32FbPrimaryUsed;                           /* 正在使用的FB */
    sint32              drmOverlayFD[DRM_FB_OVERLAY_NUM];           /* DRM BUF的文件描述符(FB句柄) */
    MPP_VO_FB_INFO_S    szVoFbOverlayInfo[DRM_FB_OVERLAY_NUM];      /* FB图层信息，FB轮换 */
    MPP_VO_FB_INFO_S    szVoFbPrimaryInfo[DRM_FB_PRIMARY_NUM];      /* FB图层信息 */
    MPP_VO_PLANE_PROPERTY_S     szVoPlaneProperty;                  /* PLANE原子操作属性 */
} MPP_VO_DRM_INFO_S;

typedef struct tagVoInfo_S
{
    sint32              s32Fd;                          /* DRM设备文件描述符 */
    uint32              u32ChnNum;                      /* 视频VO通道数目 */
    uint32              u32InWidth;                     /* 输入宽度 */
    uint32              u32InHeight;                    /* 输入高度 */
    uint32              u32OutWidth;                    /* 输出宽度 */
    uint32              u32OutHeight;                   /* 输出高度 */
    uint32              u32Fps;                         /* 输出帧率 */
    sint32              s32AlgType;                     /* 算法类型 */
    SV_BOOL             bOsdEnable;
    SV_ROT_ANGLE_E      enRotateAngle;                  /* 画面旋转角度 */
    SV_BOOL             bInit;                          /* 是否初始化 */
    uint32              u32OverlayTid;                  /* VO 出图线程 */
    uint32              u32PrimaryTid;                  /* VO 默认背景线程 */
    uint32              u32MonitorTid;                  /* VO DA寄存器监测线程 */
    SV_BOOL             bRunning;                       /* VO是否运行 */
    SV_BOOL             bInterrupt;                     /* VO是否暂停 */
    MPP_VO_DRM_INFO_S   szVoDrmInfo;                    /* VO DRM信息 */
    MPP_VO_PRIMARY_GUI_S szVoPrimaryGui;                /* VO 默认背景GUI配置 */
    VIDEO_VO_S          stVoCfg;                        /* VO 参数 */
#if (defined(BOARD_ADA32IR))
    SV_BOOL             bIrCvbs;                        /* 判断是否已经开启CVBS功能的标志位 */
#endif
} MPP_VO_INFO_S;

MPP_VO_INFO_S m_stVoInfo = {0};

sint32 modeset_create_fb(sint32 s32Fd, MPP_VO_FB_INFO_S *pszFbInfo, uint32 u32Width, uint32 u32Height, uint32 u32Format);
sint32 modeset_destroy_fb(sint32 s32Fd, MPP_VO_FB_INFO_S *pszFbInfo);
sint32 modeset_get_fb(sint32 s32Fd, sint32 s32Prime_Fd,
MPP_VO_FB_INFO_S *pszFbInfo, uint32 u32Width, uint32 u32Height, uint32 u32Format);
sint32 mpp_vo_drm_Init(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo, uint32 u32InWidth, uint32 u32InHeight,
                        uint32 u32OutWidth, uint32 u32OutHeight, uint32 u32Fps);
sint32 mpp_vo_drm_Fini(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo);
sint32 mpp_vo_drm_Display(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo, int plane_type, uint32 u32Width, uint32 u32Height);
sint32 mpp_vo_drm_ChangeFB(MPP_VO_DRM_INFO_S *pszDrmInfo, uint32 fb);
sint32 mpp_vo_drm_FlashFB(MPP_VO_DRM_INFO_S *pszDrmInfo, void *srcBuf, uint32 srcSize);
void mpp_vo_CallBack(void *MB);
void *mpp_vo_Overlay_Body(void *pvArg);
void *mpp_vo_Monitor_Body(void *pvArg);

sint32 mpp_vo_paint_PD(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_paint_PD_bottom(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_paint_PD_left_right(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_paint_PD_semiccircle(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_paint_PD_ellipse(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_paint_PD_hollow(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);
sint32 mpp_vo_insert_Bitmap(MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn);
sint32 mpp_vo_paint_PD_RectEdge(MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode);

sint32 mpp_vo_paint_APC(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn);




void *mpp_vo_Primary_Body(void *pvArg);
void *mpp_vo_RectEdge_Body(void *pvArg);

/******************************************************************************
 * 函数功能: 获取VO垂直翻转使能状态
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_TRUE - 使能垂直翻转
             SV_FALSE - 禁用垂直翻转
 * 注意    : 无
 *****************************************************************************/
SV_BOOL mpp_vo_GetFlipEnable(void)
{
    //print_level(SV_INFO, "m_stVoInfo.stVoCfg.bVoFlipEnable=%d\n",m_stVoInfo.stVoCfg.bVoFlipEnable);
    return m_stVoInfo.stVoCfg.bVoFlipEnable;
}


static long long int microtime(){
    struct timeval time;
    gettimeofday(&time, NULL); //This actually returns a struct that has microsecond precision.
    long long int microsec = ((long long)time.tv_sec * 1000000) + time.tv_usec;
    return microsec;
}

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

static sint32 get_property_id(sint32 fd, drmModeObjectProperties *props,const char* name)
{
    drmModePropertyPtr property;
    sint32 i, id = 0;

    for (i = 0; i < props->count_props; i++) {
        property = drmModeGetProperty(fd, props->props[i]);
        if (!strcmp(property->name, name))
            id = property->prop_id;
        drmModeFreeProperty(property);

        if (id)
            break;
    }

    return id;
}


sint32 modeset_create_fb(sint32 s32Fd, MPP_VO_FB_INFO_S *pszFbInfo, uint32 u32Width, uint32 u32Height, uint32 u32Format)
{
    sint32 s32Ret;
    struct drm_mode_create_dumb create = {0};
    struct drm_mode_map_dumb map = {0};

    create.width = u32Width;
    create.height = u32Height;
    create.bpp = format_to_bpp(u32Format);

    s32Ret = drmIoctl(s32Fd, DRM_IOCTL_MODE_CREATE_DUMB, &create);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmIoctl DRM_IOCTL_MODE_CREATE_DUMB failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    print_level(SV_INFO, "------------------------------------------\n");
    print_level(SV_INFO, "w:%u, h:%u, bpp:%u, pitch:%u, size:%llu\n", create.width, create.height, create.bpp, create.pitch, create.size);

    pszFbInfo->u32Pitch = create.pitch;
    pszFbInfo->u32Size = create.size;
    pszFbInfo->u32Handle = create.handle;
    pszFbInfo->u32Width = u32Width;
    pszFbInfo->u32Height = u32Height;

    uint32 u32handles[4], u32pitches[4], u32offsets[4];
    switch (u32Format){
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV12_10:
            u32handles[0] = pszFbInfo->u32Handle;
            u32pitches[0] = pszFbInfo->u32Pitch;
            u32offsets[0] = 0;
            u32handles[1] = pszFbInfo->u32Handle;
            u32pitches[1] = pszFbInfo->u32Pitch;
            u32offsets[1] = pszFbInfo->u32Pitch * pszFbInfo->u32Height;
            break;
        case DRM_FORMAT_RGB565:
        case DRM_FORMAT_BGR565:
        case DRM_FORMAT_RGB888:
        case DRM_FORMAT_BGR888:
        case DRM_FORMAT_ARGB8888:
        case DRM_FORMAT_ABGR8888:
            u32handles[0] = pszFbInfo->u32Handle;
            u32pitches[0] = pszFbInfo->u32Pitch;
            u32offsets[0] = 0;
            break;
    }

    s32Ret = drmModeAddFB2(s32Fd, u32Width, u32Height, u32Format,
            u32handles, u32pitches, u32offsets, &(pszFbInfo->u32Id), 0);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmModeAddFB2 failed! [err=%d]\n", s32Ret);
        modeset_destroy_fb(s32Fd, pszFbInfo);
        return SV_FAILURE;
    }

    map.handle = create.handle;
    s32Ret = drmIoctl(s32Fd, DRM_IOCTL_MODE_MAP_DUMB, &map);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmIoctl DRM_IOCTL_MODE_MAP_DUMB fail! [err=%d]\n", s32Ret);
        modeset_destroy_fb(s32Fd, pszFbInfo);
        return SV_FAILURE;
    }

    pszFbInfo->u8Vaddr = mmap(0, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,  s32Fd, map.offset);
    if(NULL == pszFbInfo->u8Vaddr)
    {
        print_level(SV_ERROR, "mmap failed\n [err=%d]\n", s32Ret);
        modeset_destroy_fb(s32Fd, pszFbInfo);
        return SV_FAILURE;
    }
    memset(pszFbInfo->u8Vaddr, 0x00, pszFbInfo->u32Size);
    return SV_SUCCESS;
}

sint32 modeset_destroy_fb(sint32 s32Fd, MPP_VO_FB_INFO_S *pszFbInfo)
{
    if(pszFbInfo->u32Id)
    {
        drmModeRmFB(s32Fd, pszFbInfo->u32Id);
        pszFbInfo->u32Id = 0;
    }
    if(pszFbInfo->u8Vaddr && pszFbInfo->u32Size > 0)
    {
        munmap(pszFbInfo->u8Vaddr, pszFbInfo->u32Size);
        pszFbInfo->u8Vaddr = NULL;
        pszFbInfo->u32Size = 0;
    }
    if(pszFbInfo->u32Handle)
    {
        struct drm_mode_destroy_dumb destroy = {};
        destroy.handle = pszFbInfo->u32Handle;
        drmIoctl(s32Fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
        pszFbInfo->u32Handle = 0;
    }
    return SV_SUCCESS;
}

sint32 modeset_get_fb(sint32 s32Fd, sint32 s32Prime_Fd, MPP_VO_FB_INFO_S *pszFbInfo, uint32 u32Width, uint32 u32Height, uint32 u32Format)
{
    sint32 s32Ret;
    struct drm_mode_create_dumb create = {};
    struct drm_mode_map_dumb map = {};

    create.width = u32Width;
    create.height = u32Height;
    create.bpp = format_to_bpp(u32Format);
    create.size = create.bpp * u32Width * u32Height / 8;
    create.pitch = create.bpp * u32Width / 8;
    if(u32Format == DRM_FORMAT_NV12)
    {
        create.height = u32Height * 3 / 2;
    }

    s32Ret = drmPrimeFDToHandle(s32Fd, s32Prime_Fd, &(create.handle));
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmPrimeFDToHandle [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    pszFbInfo->u32Pitch = create.pitch;
    pszFbInfo->u32Size = create.size;
    pszFbInfo->u32Handle = create.handle;
    pszFbInfo->u32Width = u32Width;
    pszFbInfo->u32Height = u32Height;

    uint32 u32handles[4]={0}, u32pitches[4]={0}, u32offsets[4]={0};
    switch (u32Format){
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV12_10:
            u32handles[0] = pszFbInfo->u32Handle;
            u32pitches[0] = pszFbInfo->u32Pitch;
            u32offsets[0] = 0;
            u32handles[1] = pszFbInfo->u32Handle;
            u32pitches[1] = pszFbInfo->u32Pitch;
            u32offsets[1] = pszFbInfo->u32Pitch * pszFbInfo->u32Height;
            break;
        case DRM_FORMAT_RGB565:
        case DRM_FORMAT_BGR565:
        case DRM_FORMAT_RGB888:
        case DRM_FORMAT_BGR888:
        case DRM_FORMAT_ARGB8888:
        case DRM_FORMAT_ABGR8888:
            u32handles[0] = pszFbInfo->u32Handle;
            u32pitches[0] = pszFbInfo->u32Pitch;
            u32offsets[0] = 0;
            break;
    }


    s32Ret = drmModeAddFB2(s32Fd, u32Width, u32Height, u32Format,
            u32handles, u32pitches, u32offsets, &(pszFbInfo->u32Id), 0);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmModeAddFB2 failed! [err=%d][%s]\n", s32Ret, strerror(errno));
        modeset_destroy_fb(s32Fd, pszFbInfo);
        return SV_FAILURE;
    }

    return SV_SUCCESS;
}



sint32 mpp_vo_drm_Init(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo, uint32 u32InWidth, uint32 u32InHeight,
                        uint32 u32OutWidth, uint32 u32OutHeight, uint32 u32Fps)
{
    sint32 s32Ret;
    uint32 u32CrtcId, u32ConnId, u32PlaneOverlayId, u32PlanePrimaryId;
    drmModeRes *pstRes;
    drmModePlaneRes *pstPlaneRes;
    drmModeConnector *pstConn;
    drmModeModeInfo szMode, szModeTmp;

    pstRes = drmModeGetResources(s32Fd);
    u32CrtcId = pstRes->crtcs[0];
    u32ConnId = pstRes->connectors[0];
    drmModeFreeResources(pstRes);

    s32Ret = drmSetClientCap(s32Fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "drmSetClientCap fail![err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    pstPlaneRes = drmModeGetPlaneResources(s32Fd);
    print_level(SV_INFO, "pstPlaneRes->count_planes:%d\n", pstPlaneRes->count_planes);
    u32PlanePrimaryId = pstPlaneRes->planes[0];
    u32PlaneOverlayId = pstPlaneRes->planes[1];
#if 0
    for(int i = 0, interr=0; i < pstPlaneRes->count_planes; i++)
    {
        drmModePlanePtr plane = drmModeGetPlane(s32Fd, pstPlaneRes->planes[i]);
        for(int j= 0; j < plane->count_formats; j++)
        {
            if(plane->formats[j] == MPP_VO_FORMAT)
            {
                u32PlaneId = pstPlaneRes->planes[i];
                interr = 1;
                break;
            }
        }
        drmModeFreePlane(plane);
        if(interr)
        {
            print_level(SV_INFO, "[%d]:success get target format\n", i);
            break;
        }
        else{
            print_level(SV_INFO, "[%d]:fail get target format\n", i);
        }
    }
#endif
    drmModeFreePlaneResources(pstPlaneRes);

    pstConn = drmModeGetConnector(s32Fd, u32ConnId);
    memcpy(&szMode, &pstConn->modes[0], sizeof(drmModeModeInfo));
    for(int i=0,flag=0; i<pstConn->count_modes; i++)
    {
        drmModeModeInfoPtr tmp_m = &pstConn->modes[i];
        printf("drmModeModeInfoPtr i:%d %s %u %d\n",i,tmp_m->name,tmp_m->vrefresh,tmp_m->type);
        char name[128];
        snprintf(name,128,"%dx%dp%d",u32OutWidth,u32OutHeight,u32Fps);
        if(strcmp(name, tmp_m->name) == 0 && tmp_m->vrefresh == u32Fps)
        {
            memcpy(&szMode, tmp_m, sizeof(drmModeModeInfo));
        }
        else if(!flag)
        {

            memcpy(&szModeTmp, tmp_m, sizeof(drmModeModeInfo));
            flag = 1;
        }
    }
    //drmModeFreeConnector(pstConn);
    print_level(SV_INFO, "szModePtr %s %u %d\n", szMode.name, szMode.vrefresh, szMode.type);
    print_level(SV_INFO, "w:%d, h:%d\n", szMode.hdisplay, szMode.vdisplay);

    //u32Width  = szMode.hdisplay;
    //u32Height = szMode.vdisplay;
    drmModeAtomicReq *pstReq;
    drmModeObjectPropertiesPtr pstProps;
    uint32 u32property_crtc_id;
    uint32 u32property_active;
    uint32 u32property_mode_id;
    uint32 u32blob_id;

/******************************************************************************************************
 * RK底层驱动有问题，需要设置一次不同的分辨率。如果ipsys重启会导致DRM设备设置一次不同分辨率才能重新启动
 * 无效设置
 ******************************************************************************************************/
#if 0
    //使能原子设置
    drmSetClientCap(s32Fd, DRM_CLIENT_CAP_ATOMIC, 1);

    //获取property信息
    pstProps = drmModeObjectGetProperties(s32Fd, u32ConnId,	DRM_MODE_OBJECT_CONNECTOR);
    u32property_crtc_id = get_property_id(s32Fd, pstProps, "CRTC_ID");
    drmModeFreeObjectProperties(pstProps);

    pstProps = drmModeObjectGetProperties(s32Fd, u32CrtcId, DRM_MODE_OBJECT_CRTC);
    u32property_active = get_property_id(s32Fd, pstProps, "ACTIVE");
    u32property_mode_id = get_property_id(s32Fd, pstProps, "MODE_ID");
    drmModeFreeObjectProperties(pstProps);

    //创建blob以存储当前模式，并返回相应的blob id
    drmModeCreatePropertyBlob(s32Fd, &szModeTmp,sizeof(drmModeModeInfo), &u32blob_id);
    pstReq = drmModeAtomicAlloc();
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_active, 1);
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_mode_id, u32blob_id);
    drmModeAtomicAddProperty(pstReq, u32ConnId, u32property_crtc_id, u32CrtcId);
    drmModeAtomicCommit(s32Fd, pstReq, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);              //提交修改请求
    drmModeAtomicFree(pstReq);
    drmModeDestroyPropertyBlob(s32Fd, u32blob_id);
#endif

/******************************************************************************************************
 * 有效设置
 ******************************************************************************************************/
    drmSetClientCap(s32Fd, DRM_CLIENT_CAP_ATOMIC, 1);
    pstProps = drmModeObjectGetProperties(s32Fd, u32ConnId, DRM_MODE_OBJECT_CONNECTOR);
    u32property_crtc_id = get_property_id(s32Fd, pstProps, "CRTC_ID");
    drmModeFreeObjectProperties(pstProps);

    pstProps = drmModeObjectGetProperties(s32Fd, u32CrtcId, DRM_MODE_OBJECT_CRTC);
    u32property_active = get_property_id(s32Fd, pstProps, "ACTIVE");
    u32property_mode_id = get_property_id(s32Fd, pstProps, "MODE_ID");
    drmModeFreeObjectProperties(pstProps);

    drmModeCreatePropertyBlob(s32Fd, &szMode,sizeof(drmModeModeInfo), &u32blob_id);
    pstReq = drmModeAtomicAlloc();
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_active, 1);
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_mode_id, u32blob_id);
    drmModeAtomicAddProperty(pstReq, u32ConnId, u32property_crtc_id, u32CrtcId);
    drmModeAtomicCommit(s32Fd, pstReq, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
    drmModeAtomicFree(pstReq);
    drmModeDestroyPropertyBlob(s32Fd, u32blob_id);

    MPP_VO_PLANE_PROPERTY_S *pstPlaneProperty = &pszDrmInfo->szVoPlaneProperty;
    pstProps = drmModeObjectGetProperties(s32Fd, u32PlaneOverlayId, DRM_MODE_OBJECT_PLANE);
    pstPlaneProperty->u32propertyType = get_property_id(s32Fd, pstProps, "type");
    pstPlaneProperty->u32propertyCrtcId = get_property_id(s32Fd, pstProps, "CRTC_ID");
    pstPlaneProperty->u32propertyFbId = get_property_id(s32Fd, pstProps, "FB_ID");
    pstPlaneProperty->u32propertyCrtcX = get_property_id(s32Fd, pstProps, "CRTC_X");
    pstPlaneProperty->u32propertyCrtcY = get_property_id(s32Fd, pstProps, "CRTC_Y");
    pstPlaneProperty->u32propertyCrtcW = get_property_id(s32Fd, pstProps, "CRTC_W");
    pstPlaneProperty->u32propertyCrtcH = get_property_id(s32Fd, pstProps, "CRTC_H");
    pstPlaneProperty->u32propertySrcX = get_property_id(s32Fd, pstProps, "SRC_X");
    pstPlaneProperty->u32propertySrcY = get_property_id(s32Fd, pstProps, "SRC_Y");
    pstPlaneProperty->u32propertySrcW = get_property_id(s32Fd, pstProps, "SRC_W");
    pstPlaneProperty->u32propertySrcH = get_property_id(s32Fd, pstProps, "SRC_H");
    pstPlaneProperty->u32propertyZpos = get_property_id(s32Fd, pstProps, "ZPOS");
    drmModeFreeObjectProperties(pstProps);

    for(int i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        MPP_VO_FB_INFO_S *pszFbInfo = &pszDrmInfo->szVoFbOverlayInfo[i];
        sint32 s32Prime_Fd = pszDrmInfo->drmOverlayFD[i];
        s32Ret = modeset_get_fb(s32Fd, s32Prime_Fd, pszFbInfo, u32InWidth, u32InHeight, MPP_VO_OVERLAY_FORMAT);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "modeset_get_fb[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }
    }

#if ((BOARD == BOARD_ADA32V2) || BOARD == BOARD_ADA32IR || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1\
    || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    for(int i=0; i<DRM_FB_PRIMARY_NUM; i++)
    {
        int primary_width  = 1280;
        int primary_height = 720;
        if(i == 1)
        {
            primary_width  = 1920;
            primary_height = 1080;
        }
        MPP_VO_FB_INFO_S *pszFbInfo = &pszDrmInfo->szVoFbPrimaryInfo[i];
        //s32Ret = modeset_create_fb(s32Fd, pszFbInfo, 1280, 720, MPP_VO_PRIMARY_FORMAT);
        //s32Ret = modeset_create_fb(s32Fd, pszFbInfo, u32OutWidth, u32OutHeight, MPP_VO_PRIMARY_FORMAT);
        s32Ret = modeset_create_fb(s32Fd, pszFbInfo, primary_width, primary_height, MPP_VO_PRIMARY_FORMAT); //Primary Plane 输入输出尺寸不匹配会出现问题
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "modeset_get_fb[%d] failed! [err=%d]\n", i, s32Ret);
            return SV_FAILURE;
        }
    }
#endif

    pszDrmInfo->u32CrtcId   = u32CrtcId;
    pszDrmInfo->u32ConnId   = u32ConnId;
    pszDrmInfo->u32PlanePrimaryId  = u32PlanePrimaryId;
    pszDrmInfo->u32PlaneOverlayId  = u32PlaneOverlayId;
    pszDrmInfo->u32FbOverlayUsed = 0;
    pszDrmInfo->u32FbPrimaryUsed = 0;
    return SV_SUCCESS;
}

sint32 mpp_vo_drm_Fini(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo)
{
    sint32 s32Ret;
    MPP_VO_FB_INFO_S *pszFbInfo;
    for(int i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        pszFbInfo = &pszDrmInfo->szVoFbOverlayInfo[i];
        s32Ret = modeset_destroy_fb(s32Fd, pszFbInfo);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "modeset_destroy_fb failed! [err=%d]\n", s32Ret);
            return SV_FAILURE;
        }
    }

#if ((BOARD == BOARD_ADA32V2) \
    || BOARD == BOARD_ADA32IR || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1\
    || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    for(int i=0; i<DRM_FB_PRIMARY_NUM; i++)
    {
        pszFbInfo = &pszDrmInfo->szVoFbPrimaryInfo[i];
        s32Ret = modeset_destroy_fb(s32Fd, pszFbInfo);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "modeset_destroy_fb failed! [err=%d]\n", s32Ret);
            return SV_FAILURE;
        }
    }
#endif
    return SV_SUCCESS;
}

sint32 mpp_vo_drm_Display(sint32 s32Fd, MPP_VO_DRM_INFO_S *pszDrmInfo, int plane_type, uint32 u32Width, uint32 u32Height)
{
    uint32 u32PlaneOverlayId;
    uint32 index, u32FB_Id;
    uint32 u32InWidth, u32InHeight;
    uint32 u32OutWidth, u32OutHeight;
    drmModeAtomicReq *pstReq;
    MPP_VO_PLANE_PROPERTY_S *pszProperty = &pszDrmInfo->szVoPlaneProperty;

    u32OutWidth  = u32Width;
    u32OutHeight = u32Height;

    if(plane_type == 0)
    {
        index = pszDrmInfo->u32FbOverlayUsed;
        u32PlaneOverlayId = pszDrmInfo->u32PlaneOverlayId;
        u32FB_Id = pszDrmInfo->szVoFbOverlayInfo[index].u32Id;
        u32InWidth = pszDrmInfo->szVoFbOverlayInfo[index].u32Width;
        u32InHeight = pszDrmInfo->szVoFbOverlayInfo[index].u32Height;
    }
    else if(plane_type == 1)
    {
        index = pszDrmInfo->u32FbPrimaryUsed;
        u32PlaneOverlayId = pszDrmInfo->u32PlanePrimaryId;
        u32FB_Id = pszDrmInfo->szVoFbPrimaryInfo[index].u32Id;
        u32InWidth = pszDrmInfo->szVoFbPrimaryInfo[index].u32Width;
        u32InHeight = pszDrmInfo->szVoFbPrimaryInfo[index].u32Height;

    }

    pstReq  = drmModeAtomicAlloc();
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyCrtcId, pszDrmInfo->u32CrtcId);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyFbId, u32FB_Id);
    /* FB 输入配置*/
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertySrcX, 0);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertySrcY, 0);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertySrcW, u32InWidth << 16);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertySrcH, u32InHeight << 16);
    /* CRTC 输出配置 */
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyCrtcX, 0);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyCrtcY, 0);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyCrtcW, u32OutWidth);
    drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyCrtcH, u32OutHeight);


    if(plane_type == 0)
    {
        drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyZpos, 0);
    }
    else
    {
        drmModeAtomicAddProperty(pstReq, u32PlaneOverlayId, pszProperty->u32propertyZpos, 1);
    }
    drmModeAtomicCommit(s32Fd, pstReq, 0, NULL);
    drmModeAtomicFree(pstReq);

    return SV_SUCCESS;
}

sint32 mpp_vo_drm_ChangeFB(MPP_VO_DRM_INFO_S *pszDrmInfo, uint32 fb)
{
    uint32 i;
    for(i = 0; i < DRM_FB_OVERLAY_NUM; i++)
    {
        if(fb == pszDrmInfo->drmOverlayFD[i])
        {
            break;
        }
    }

    if(i >= DRM_FB_OVERLAY_NUM)
    {
        print_level(SV_INFO, "Cannot find legal FB\n");
        return SV_FAILURE;
    }

    m_stVoInfo.szVoDrmInfo.u32FbOverlayUsed = i;
    return SV_SUCCESS;
}

sint32 mpp_vo_drm_FlashFB(MPP_VO_DRM_INFO_S *pszDrmInfo, void *srcBuf, uint32 srcSize)
{
    uint32 index, dstSize;
    void *dstBuf;

    index = pszDrmInfo->u32FbOverlayUsed;
    dstSize = pszDrmInfo->szVoFbOverlayInfo[index].u32Size;
    dstBuf = pszDrmInfo->szVoFbOverlayInfo[index].u8Vaddr;

    if(dstSize < srcSize)
    {
        print_level(SV_ERROR, "dstSize:%d is smaller than srcSize:%d\n", dstSize, srcSize);
        return SV_FAILURE;
    }

    memcpy(dstBuf, srcBuf, srcSize);
    return SV_SUCCESS;
}

sint32 mpp_vo_GetFrame(sint32 s32Chn, void **ppvBuf)
{
    sint32 s32Ret = 0;

#if (BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1)
    s32Ret = mpp_vpss_GetFrame(0, s32Chn, ppvBuf);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vpss_GetFrame timeout\n");
        sleep_ms(100);
        return SV_FAILURE;
    }
#elif (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
    s32Ret = mpp_vi_GetFrame(0, s32Chn, ppvBuf);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vpss_GetFrame timeout\n");
        sleep_ms(100);
        return SV_FAILURE;
    }
if (BOARD_IsCustomer(BOARD_C_ADA32V2_201368))
{
    // 获取到VI帧后，检查是否需要执行垂直翻转
    SV_BOOL bFlipEnabled = mpp_vo_GetFlipEnable();
    if (bFlipEnabled)
    {
        void *szMB = *ppvBuf;
        void *pbmp;
        MB_IMAGE_INFO_S image_info;

        // 获取图像信息
        s32Ret = RK_MPI_MB_GetImageInfo(szMB, &image_info);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RK_MPI_MB_GetImageInfo fail! [err=%d]\n", s32Ret);
            return SV_FAILURE;
        }

        // 获取图像数据指针
        pbmp = RK_MPI_MB_GetPtr(szMB);
        if(pbmp == NULL)
        {
            print_level(SV_ERROR, "RK_MPI_MB_GetPtr fail\n");
            return SV_FAILURE;
        }

        // 开始访问CPU内存
        RK_MPI_MB_BeginCPUAccess(szMB, RK_FALSE);

        // 执行垂直翻转
        rga_buffer_t src = {0};
        rga_buffer_t dst = {0};
        IM_STATUS status;

        // 配置源缓冲区
        src.fd = -1;  // 不使用fd
        src.vir_addr = pbmp;
        src.width = image_info.u32Width;
        src.height = image_info.u32Height;
        src.wstride = image_info.u32HorStride;
        src.hstride = image_info.u32VerStride;
        src.format = RK_FORMAT_YCbCr_420_SP;

        size_t frame_size = image_info.u32HorStride * image_info.u32VerStride * 3 / 2;
        void* flip_buf = malloc(frame_size);
        if (!flip_buf) {
            print_level(SV_ERROR, "malloc flip_buf failed!");
            RK_MPI_MB_EndCPUAccess(szMB, RK_FALSE);
            return SV_FAILURE;
        }

        dst.fd = -1;  // 不使用fd
        dst.vir_addr = flip_buf;
        dst.width = image_info.u32Width;
        dst.height = image_info.u32Height;
        dst.wstride = image_info.u32HorStride;
        dst.hstride = image_info.u32VerStride;
        dst.format = RK_FORMAT_YCbCr_420_SP;

        // 执行垂直翻转
        status = imflip(src, dst, IM_HAL_TRANSFORM_FLIP_V);
        if (status != IM_STATUS_SUCCESS) {
            print_level(SV_ERROR, "RGA flip failed! [err=%d]", status);
            free(flip_buf);
            RK_MPI_MB_EndCPUAccess(szMB, RK_FALSE);
            return SV_FAILURE;
        }

        // 把翻转后的数据拷贝回原buffer
        memcpy(pbmp, flip_buf, frame_size);
        free(flip_buf);

        // 结束访问CPU内存
        RK_MPI_MB_EndCPUAccess(szMB, RK_FALSE);
    }
}
#elif (BOARD == BOARD_ADA32IR)
    s32Ret = mpp_ir_vmix_GetFrame(ppvBuf);
    if (s32Ret != SV_SUCCESS)
    {
        //print_level(SV_ERROR, "mpp_ir_vmix_GetFrame timeout\n");
        sleep_ms(10);
        return SV_FAILURE;
    }
#else
    s32Ret = mpp_vdec_GetFrame(ppvBuf);
    if (s32Ret != SV_SUCCESS)
    {
        sleep_ms(50);
        return SV_FAILURE;
    }
#endif

    return SV_SUCCESS;
}

sint32 mpp_vo_ReleaseFrame(void **ppvBuf)
{
#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1)
    mpp_vpss_ReleaseFrame(ppvBuf);
#elif ( BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
    mpp_vi_ReleaseFrame(ppvBuf);
#elif (BOARD == BOARD_ADA32IR)
    mpp_ir_vmix_ReleaseFrame(ppvBuf);
#else
    mpp_vdec_ReleaseFrame(ppvBuf);
#endif
	return SV_SUCCESS;
}

sint32 mpp_vo_GetFd(void *pvBuf)
{
    sint32 mb_fd;

#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    mb_fd = RK_MPI_MB_GetFD(pvBuf);
#elif (BOARD == BOARD_ADA32IR)
    mb_fd = mpp_ir_vmix_GetFD(pvBuf);
#else
    mb_fd = mpp_vdec_GetFD(pvBuf);
#endif
    return mb_fd;
}

/******************************************************************************
 * 函数功能: 初始化VO模块
 * 输入参数: pstVoConf --- 视频输出配置参数
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_Init(MPP_VO_CONF_S *pstVoConf)
{
    uint32 i, j;
    sint32 s32Ret;
    sint32 s32VpssGrp = 0;
    sint32 s32VpssChn = MPP_VPSS_CHN_VO;
    sint32 s32VoChn;
    sint32 s32Fd;
    sint32 s32RetryTime = 0;
    void* szMB[DRM_FB_OVERLAY_NUM] = {NULL};
    MB_IMAGE_INFO_S stImageInfo;

    uint32 u32InWidth, u32InHeight, u32OutWidth, u32OutHeight, u32Fps;

    u32InWidth   = pstVoConf->stInSize.u32Width;
    u32InHeight  = pstVoConf->stInSize.u32Height;
    u32OutWidth  = pstVoConf->stOutSize.u32Width;
    u32OutHeight = pstVoConf->stOutSize.u32Height;
    u32Fps = pstVoConf->u32Fps;

    print_level(SV_INFO, "OUT w:%d, h:%d, fps:%d\n", u32OutWidth, u32OutHeight, u32Fps);

    if((u32OutWidth != 1920 && u32OutWidth != 1280) ||
       (u32InHeight != 1080 && u32InHeight !=  720) ||
       (u32Fps != 30 && u32Fps != 25))
    {
        u32OutWidth     = 1920;
        u32OutHeight    = 1080;
        u32Fps          = 30;
    }


#if (BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1)
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        s32Ret = mpp_vpss_GetFrame(0, s32VpssChn, &szMB[i]);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mpp_vpss_GetFrame[%d %d] failed [err=%d]\n", 0, i, s32Ret);
            for(j=0; j<i; j++)
            {
                mpp_vpss_ReleaseFrame(&szMB[j]);
            }
            return RK_FAILURE;
        }
        m_stVoInfo.szVoDrmInfo.drmOverlayFD[i] = RK_MPI_MB_GetFD(szMB[i]);
    }
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        mpp_vpss_ReleaseFrame(&szMB[i]);
    }
#elif (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        s32RetryTime = 0;
        while (s32RetryTime < 3)
        {
            s32Ret = mpp_vi_GetFrame(0, s32VpssChn, &szMB[i]);
            if (SV_SUCCESS == s32Ret)
            {
                break;
            }

            s32RetryTime++;
        }

        if(s32RetryTime >= 3)
        {
            print_level(SV_ERROR, "mpp_vpss_GetFrame[%d %d] failed [err=%d]\n", 0, i, s32Ret);
            for(j=0; j<i; j++)
            {
                mpp_vi_ReleaseFrame(&szMB[j]);
            }
            return RK_FAILURE;
        }
        m_stVoInfo.szVoDrmInfo.drmOverlayFD[i] = RK_MPI_MB_GetFD(szMB[i]);
    }
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        mpp_vi_ReleaseFrame(&szMB[i]);
    }
#elif (BOARD == BOARD_ADA32IR)
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        s32Ret = mpp_ir_vmix_GetDrmAddr(i, &szMB[i]);
        if(SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp vdec get drm addr error\n");
            return SV_FAILURE;
        }
        m_stVoInfo.szVoDrmInfo.drmOverlayFD[i] = mpp_ir_vmix_GetFD(szMB[i]);
    }
#else
    for(i=0; i<DRM_FB_OVERLAY_NUM; i++)
    {
        s32Ret = mpp_vdec_GetDrmAddr(i, &szMB[i]);
        if(SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "mpp vdec get drm addr error\n");
            return SV_FAILURE;
        }
        m_stVoInfo.szVoDrmInfo.drmOverlayFD[i] = mpp_vdec_GetFD(szMB[i]);
    }
#endif

    s32Fd = open(MPP_FRAMEBUFFER_FD, O_RDWR | O_CLOEXEC);
    if(s32Fd < 0)
    {
        print_level(SV_ERROR, "open %s fail![err=%d]\n", MPP_FRAMEBUFFER_FD, s32Fd);
        return SV_FAILURE;
    }

    s32Ret = mpp_vo_drm_Init(s32Fd, &m_stVoInfo.szVoDrmInfo, u32InWidth, u32InHeight, u32OutWidth, u32OutHeight, u32Fps);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR,"mpp_vo_drm_Init failed [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

#if ((BOARD == BOARD_ADA32V2) \
    || BOARD == BOARD_ADA32IR || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 \
    || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    MPP_VO_PRIMARY_GUI_S *pszVoPrimaryGui = &m_stVoInfo.szVoPrimaryGui;
    for(i = 0; i < MEDIA_CHNNUM; i++)
    {
        memcpy(&pszVoPrimaryGui->stAlgExtern[i], &pstVoConf->stAlgExtern[i], sizeof(VALG_EXTERN_S));
    }
    pszVoPrimaryGui->enSplitMode = pstVoConf->enSplitMode;
    pszVoPrimaryGui->bUpdate = SV_TRUE;
#endif

    print_level(SV_INFO, "(%lf, %lf)(%lf, %lf)\n", pstVoConf->stAlgExtern->stApcParam.astApcDetectionPoints[0].dX,
                                                pstVoConf->stAlgExtern->stApcParam.astApcDetectionPoints[0].dY,
                                                pstVoConf->stAlgExtern->stApcParam.astApcDetectionPoints[1].dX,
                                                pstVoConf->stAlgExtern->stApcParam.astApcDetectionPoints[1].dY);

    m_stVoInfo.s32Fd = s32Fd;
    m_stVoInfo.s32AlgType   = pstVoConf->s32AlgType;
    m_stVoInfo.u32ChnNum    = pstVoConf->u32ChnNum;
    m_stVoInfo.u32InWidth   = u32InWidth;
    m_stVoInfo.u32InHeight  = u32InHeight;
    m_stVoInfo.u32OutWidth  = u32OutWidth;
    m_stVoInfo.u32OutHeight = u32OutHeight;
    m_stVoInfo.u32Fps       = u32Fps;
    m_stVoInfo.bInit = SV_TRUE;
    m_stVoInfo.bOsdEnable = pstVoConf->bOsdEnable;
    m_stVoInfo.enRotateAngle = pstVoConf->enRotateAngle;
    m_stVoInfo.stVoCfg.u32FrmRate = u32Fps;
    m_stVoInfo.stVoCfg.u32OutWidth = u32OutWidth;
    m_stVoInfo.stVoCfg.u32OutHeight = u32OutHeight;
    m_stVoInfo.stVoCfg.enVoSplitMode = pstVoConf->enSplitMode;
    m_stVoInfo.stVoCfg.bOsdEnable = pstVoConf->bOsdEnable;

    return RK_SUCCESS;
}

/******************************************************************************
 * 函数功能: 去初始化VO模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_Fini()
{
    int i;
    sint32 s32Ret;
    sint32 s32VpssGrp = 0;
    sint32 s32VpssChn = MPP_VPSS_CHN_VO;
    sint32 s32VoChn;

    if(!m_stVoInfo.bInit)
    {
        return ERR_UNEXIST;
    }
    m_stVoInfo.bInit = SV_FALSE;

    s32Ret = mpp_vo_drm_Fini(m_stVoInfo.s32Fd, &m_stVoInfo.szVoDrmInfo);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR,"mpp_vo_drm_Init failed [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    close(m_stVoInfo.s32Fd);
    m_stVoInfo.s32Fd = 0;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 启动VO模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_Start()
{
    uint32 u32OverlayTid, u32PrimaryTid, u32MonitorTid;
    sint32 s32Ret;
    MPP_CHN_S rkmode;
    pthread_attr_t 	attr;

    m_stVoInfo.bRunning = SV_TRUE;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);       //设置为分离线程

    s32Ret = pthread_create(&u32OverlayTid, &attr, mpp_vo_Overlay_Body, &m_stVoInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VO failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }

#if ((BOARD == BOARD_ADA32V2) \
    || BOARD == BOARD_ADA32IR || BOARD == BOARD_ADA900V1 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4) || (BOARD == BOARD_HDW845V1))
    s32Ret = pthread_create(&u32PrimaryTid, &attr, mpp_vo_Primary_Body, &m_stVoInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VO failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }
#endif

#if (BOARD == BOARD_DMS31V2)
    s32Ret = pthread_create(&u32MonitorTid, &attr, mpp_vo_Monitor_Body, &m_stVoInfo);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "Start thread for VO failed! [err: %s]\n", strerror(errno));
        return s32Ret;
    }
#endif

    m_stVoInfo.u32OverlayTid = u32OverlayTid;
    m_stVoInfo.u32PrimaryTid = u32PrimaryTid;
    m_stVoInfo.u32MonitorTid = u32MonitorTid;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 停止VO模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_Stop()
{
    sint32 s32Ret = 0;
    void * pvRetval = NULL;

    m_stVoInfo.bRunning = SV_FALSE;

    //s32Ret = pthread_join(m_stVoInfo.u32OverlayTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VO failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
#if ((BOARD == BOARD_ADA32V2) \
    || BOARD == BOARD_ADA32IR || BOARD == BOARD_ADA47V1 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    //s32Ret = pthread_join(m_stVoInfo.u32PrimaryTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VO failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
#endif

#if (BOARD == BOARD_DMS31V2)
    //s32Ret = pthread_join(m_stVoInfo.u32MonitorTid, &pvRetval);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "Stop thread for VO failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
#endif


    return SV_SUCCESS;
}

sint32 mpp_vo_Interrupt(SV_BOOL bInterrupt)
{
    m_stVoInfo.bInterrupt = (bInterrupt == SV_TRUE);
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: VO模块线程体(显示摄像头画面)
 * 输入参数: pstVoInfo --- 视频编码控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_vo_Monitor_Body(void *pvArg)
{
    sint32 s32Ret = 0, i;
    char szCmd[128] = {0};
    char szBuf[64] = {0};
    char szBufff[64] = {0};
    char szBuf00[64] = {0};
    char szBuf3d[64] = {0};
    char szBuf5c[64] = {0};
    char szBuf5d[64] = {0};
    MPP_VO_INFO_S *pstVoInfo = (MPP_VO_INFO_S *)pvArg;
    uint32 u32FpsActual = pstVoInfo->stVoCfg.u32FrmRate;

    s32Ret = prctl(PR_SET_NAME, "mpp_vo_Monitor_Body");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }


    while (pstVoInfo->bRunning)
    {
        sleep_ms(1000);

        strcpy(szCmd, "i2cget -f -y 3 0x30 0xff");
        s32Ret = SAFE_System_Recv(szCmd, szBufff, 64);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "exec cmd %s failed!\n", szCmd);
            goto exit;
        }
        COMMON_CutLineBreak(szBufff);

        do
        {
            if (NULL != strstr(szBufff, "0x02"))
            {
                break;
            }

            print_level(SV_WARN, "warning!!! DA is not in bank2!!!\n");

            #if 0
            s32Ret = mpp_vo_drm_Fini(pstVoInfo->s32Fd, &pstVoInfo->szVoDrmInfo);
            if (s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR,"mpp_vo_drm_Init failed [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }

            s32Ret = mpp_vo_drm_Init(pstVoInfo->s32Fd, &pstVoInfo->szVoDrmInfo, pstVoInfo->u32InWidth, pstVoInfo->u32InHeight, pstVoInfo->u32OutWidth, pstVoInfo->u32OutHeight, pstVoInfo->u32Fps);
            if (s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR,"mpp_vo_drm_Init failed [err=%d]\n", s32Ret);
                return SV_FAILURE;
            }
            #else

            u32FpsActual = pstVoInfo->stVoCfg.u32FrmRate;
            if (25 == pstVoInfo->stVoCfg.u32FrmRate)
            {
                pstVoInfo->stVoCfg.u32FrmRate = 30;
            }
            else
            {
                pstVoInfo->stVoCfg.u32FrmRate = 25;
            }
            print_level(SV_INFO, "change fps to %dfps temporarily\n", pstVoInfo->stVoCfg.u32FrmRate);

            s32Ret = mpp_vo_ReCreateChannel(&pstVoInfo->stVoCfg);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_ReCreateChannel failed!\n", szCmd);
                break;
            }

            sleep_ms(1000);

            pstVoInfo->stVoCfg.u32FrmRate = u32FpsActual;
            print_level(SV_INFO, "reset fps to %dfps\n", pstVoInfo->stVoCfg.u32FrmRate);
            s32Ret = mpp_vo_ReCreateChannel(&pstVoInfo->stVoCfg);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_ReCreateChannel failed!\n", szCmd);
                break;
            }

            #endif
            sleep_ms(1000);

            strcpy(szCmd, "i2cset -f -y 3 0x30 0xff 0x02");
            s32Ret = SAFE_System(szCmd, NORMAL_WAIT_TIME);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "exec cmd %s failed!\n", szCmd);
                break;
            }
        }while(0);


        #if 0
        strcpy(szCmd, "i2cget -f -y 3 0x30 0x00");
        s32Ret = SAFE_System_Recv(szCmd, szBuf, 64);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "exec cmd %s failed!\n", szCmd);
            goto exit;
        }
        COMMON_CutLineBreak(szBuf);
        strcpy(szBuf00, szBuf);

        strcpy(szCmd, "i2cget -f -y 3 0x30 0x3d");
        s32Ret = SAFE_System_Recv(szCmd, szBuf, 64);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "exec cmd %s failed!\n", szCmd);
            goto exit;
        }
        COMMON_CutLineBreak(szBuf);
        strcpy(szBuf3d, szBuf);

        if (NULL == strstr(szBuf00, "0xfe") || NULL == strstr(szBuf3d, "0x80"))
        {
            print_level(SV_WARN, "warning!!! DA bank2 register 0x00=%s, 0x3d=%s\n", szBuf00, szBuf3d);
        }
        #endif

exit:
        continue;
    }

    return NULL;
}

/******************************************************************************
 * 函数功能: VO模块线程体(显示摄像头画面)
 * 输入参数: pstVoInfo --- 视频编码控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_vo_Overlay_Body(void *pvArg)
{
    sint32 s32Ret = 0, i;
    void *szMB = NULL, *szMB_S = NULL;
    sint32 s32VpssGrp = 0;
    sint32 s32VpssChn = MPP_VPSS_CHN_VO;
    struct timeval timeout = {2, 0};

    MPP_VO_INFO_S *pstVoInfo = (MPP_VO_INFO_S *)pvArg;
    sint32 mb_fd;
    uint32 use_Index;


    fd_set read_fds, static_fds;
    long long int start_time, end_time;
    if(m_stVoInfo.bInit != SV_TRUE)
    {
        return ERR_NULL_PTR;
    }

    s32Ret = prctl(PR_SET_NAME, "mpp_vo_Overlay_Body");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }


    while(pstVoInfo->bRunning)
    {

#if (defined(BOARD_ADA32IR))
        if(pstVoInfo->bIrCvbs == SV_TRUE)
        {
            sleep_ms(1000);
            continue;
        }
#endif
        s32Ret = mpp_vo_GetFrame(s32VpssChn, &szMB);
        if(s32Ret != SV_SUCCESS)
        {
            continue;
        }

        mb_fd = mpp_vo_GetFd(szMB);
        use_Index = pstVoInfo->szVoDrmInfo.u32FbOverlayUsed;
        if(pstVoInfo->szVoDrmInfo.drmOverlayFD[use_Index] != mb_fd)
        {
            s32Ret = mpp_vo_drm_ChangeFB(&pstVoInfo->szVoDrmInfo, mb_fd);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "mpp_vo_drm_ChangeFB failed [err=%d]\n", s32Ret);
                mpp_vo_ReleaseFrame(&szMB);
                continue;
            }
        }

        s32Ret = mpp_vo_drm_Display(pstVoInfo->s32Fd, &pstVoInfo->szVoDrmInfo, 0, pstVoInfo->u32OutWidth, pstVoInfo->u32OutHeight);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mpp_vo_drm_FlashFB failed [err=%d]\n", s32Ret);
            mpp_vo_ReleaseFrame(&szMB);
            continue;
        }

        if(szMB_S != NULL)
        {
            mpp_vo_ReleaseFrame(&szMB_S);
        }

        szMB_S = szMB;
    }

    if(szMB_S != NULL)
    {
        mpp_vo_ReleaseFrame(&szMB_S);
    }

    return NULL;
}

/******************************************************************************
 * 函数功能: VO模块线程体(显示固定前景)
 * 输入参数: point --- 坐标映射点
             enSplitMode --- 分屏模式
             s32Chn --- 通道号
             s32Num --- 数量
 * 输出参数: point --- 坐标映射点
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_Mapping(MPP_GUI_POINT_S *point, SPLIT_MODE enSplitMode, sint32 s32Chn, sint32 s32Num)
{
    sint32 s32Ret, i;
    float xbias = 0.0, ybias = 0.0, xscale = 1.0, yscale = 1.0;

    if(point == NULL)
    {
        return ERR_NULL_PTR;
    }

    switch(enSplitMode)
    {
        case MEDIA_SPLIT_ONE:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1;
                yscale = 1;
            }
            else
            {
                xbias = 0;
                ybias = 0;
                xscale = 0;
                yscale = 0;
            }
            break;
        case MEDIA_SPLIT_TWO:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xbias = (1920 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            break;
        case MEDIA_SPLIT_THREE:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xbias = (1920 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 2)
            {
                xbias = (1920 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                ybias = (1080 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_ONE:
            if(s32Chn == 1)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1;
                yscale = 1;
            }
            else
            {
                xbias = 0;
                ybias = 0;
                xscale = 0;
                yscale = 0;
            }
            break;
        case MEDIA_SPLIT_IR_OSD:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xbias = 1350 / 1.0 / 1920;
                ybias = 50 / 1.0 / 1080;
                xscale = 512 / 1.0 / 1920;
                yscale = 288 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_OSD_2:
            if(s32Chn == 1)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1;
                yscale = 1;
            }
            else if(s32Chn == 0)
            {
                xbias = 1350 / 1.0 / 1920;
                ybias = 50 / 1.0 / 1080;
                xscale = 512 / 1.0 / 1920;
                yscale = 288 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_FIVE_1:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1280 / 1.0 / 1920;
                yscale = 720 /1.0 / 1080;
            }
            else if(s32Chn == 1)
            {
                xbias = 1280 / 1.0 / 1920;
                ybias = 0;
                xscale = 640 / 1.0 / 1920;
                yscale = 360 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_FIVE_2:
            if(s32Chn == 0)
            {
                xbias = 1280 / 1.0 / 1920;
                ybias = 0;
                xscale = 640 / 1.0 / 1920;
                yscale = 360 / 1.0 / 1080;

            }
            else if(s32Chn == 1)
            {
                xbias = 0;
                ybias = 0;
                xscale = 1280 / 1.0 / 1920;
                yscale = 720 /1.0 / 1080;
            }
            break;

        case MEDIA_SPLIT_FOUR:
        default:
            if(s32Chn == 0)
            {
                xbias = 0;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 1)
            {
                xbias = (1920 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                ybias = 0;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 2)
            {
                xbias = 0;
                ybias = (1080 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 3)
            {
                xbias = (1920 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                ybias = (1080 + VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            break;
    }

    for(i = 0; i < s32Num; i++)
    {
        point[i].x = xbias + point[i].x * xscale;

        point[i].y = ybias + point[i].y * yscale;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 映射长度
 * 输入参数: point --- x为宽，y为高
             enSplitMode --- 分屏模式
             s32Chn --- 通道号
             s32Num --- 数量
 * 输出参数: point --- 坐标映射点
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_MappingLen(MPP_GUI_POINT_S *point, SPLIT_MODE enSplitMode, sint32 s32Chn, sint32 s32Num)
{
    sint32 s32Ret, i;
    float xscale = 1.0, yscale = 1.0;

    if(point == NULL)
    {
        return ERR_NULL_PTR;
    }

    switch(enSplitMode)
    {
        case MEDIA_SPLIT_ONE:
            if(s32Chn == 0)
            {
                xscale = 1;
                yscale = 1;
            }
            else
            {
                xscale = 0;
                yscale = 0;
            }
            break;
        case MEDIA_SPLIT_TWO:
            if(s32Chn == 0)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            break;
        case MEDIA_SPLIT_THREE:
            if(s32Chn == 0)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 2)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_ONE:
            if(s32Chn == 1)
            {
                xscale = 1;
                yscale = 1;
            }
            else
            {
                xscale = 0;
                yscale = 0;
            }
            break;
        case MEDIA_SPLIT_IR_OSD:
            if(s32Chn == 0)
            {
                xscale = 1;
                yscale = 1;
            }
            else if(s32Chn == 1)
            {
                xscale = 512 / 1.0 / 1920;
                yscale = 288 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_OSD_2:
            if(s32Chn == 1)
            {
                xscale = 1;
                yscale = 1;
            }
            else if(s32Chn == 0)
            {
                xscale = 512 / 1.0 / 1920;
                yscale = 288 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_FIVE_1:
            if(s32Chn == 0)
            {
                xscale = 1280 / 1.0 / 1920;
                yscale = 720 /1.0 / 1080;
            }
            else if(s32Chn == 1)
            {
                xscale = 640 / 1.0 / 1920;
                yscale = 360 / 1.0 / 1080;
            }
            break;
        case MEDIA_SPLIT_IR_FIVE_2:
            if(s32Chn == 0)
            {
                xscale = 640 / 1.0 / 1920;
                yscale = 360 / 1.0 / 1080;

            }
            else if(s32Chn == 1)
            {
                xscale = 1280 / 1.0 / 1920;
                yscale = 720 /1.0 / 1080;
            }
            break;

        case MEDIA_SPLIT_FOUR:
        default:
            if(s32Chn == 0)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 1)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 2)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            else if(s32Chn == 3)
            {
                xscale = (1920 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1920;
                yscale = (1080 - VMIX_BLANK_LINE_WIDTH) / 2.0 / 1080;
            }
            break;
    }

    for(i = 0; i < s32Num; i++)
    {
        point[i].x = point[i].x * xscale;
        point[i].y = point[i].y * yscale;
    }

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: VO模块线程体(显示固定前景)
 * 输入参数: pstVoInfo --- VO控制信息
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
void * mpp_vo_Primary_Body(void *pvArg)
{
    sint32 s32Ret = 0, split, n, i, j, k;
    SV_BOOL bNoPerson = SV_FALSE;
    sint32 s32Chn = 0;
    static int RectState = 0;
    MPP_VO_INFO_S *pstVoInfo = (MPP_VO_INFO_S *)pvArg;
    MPP_GUI_COLOR szcolor[3];
    MPP_GUI_COLOR stGuiColor = {0};
    MPP_GUI_POINT_S points[8], pointsZone[2];
    MPP_GUI_POINT_S pointsPollow[2];
    SV_BOOL bRoiEnable[3];  /* 对应三个区域红黄绿 */
    MPP_GUI_IMAGE_S stGuiImage;
    SPLIT_MODE enSplitMode;
    MPP_VO_FB_INFO_S *pstVoFbInfo = NULL;

    VALG_EXTERN_S *pstAlgExtern;
    SV_POINT2_S *PdPoint;

    MEDIA_GUI_DRAW_S stMediaGuiDraw = {0};
    MEDIA_GUI_LINE_S stGuiLine = {0};
    MEDIA_GUI_CIRCLE_S stGuiCircle = {0};
    MEDIA_GUI_NULL_S stGuiNull;
    uint16 u16mask;
    SV_BOOL bDectPdCar = SV_FALSE;
    SV_BOOL bDectPdCar_Last = SV_FALSE;
    SV_BOOL bDectUpdate = SV_FALSE;

    s32Ret = prctl(PR_SET_NAME, "mpp_vo_Primary_Body_PD");
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "prctl PR_SET_NAME failed! [err:%s]\n", strerror(errno));
    }

    split = 1;
    szcolor[0].u32color = GUI_COLOR_GREEN  & 0x3fffffff;
    szcolor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    szcolor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;

    if (BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        for(i = 0; i < DRM_FB_PRIMARY_NUM; i++)
        {
            if(pstVoInfo->u32OutHeight == pstVoInfo->szVoDrmInfo.szVoFbPrimaryInfo[i].u32Height)
            {
                pstVoInfo->szVoDrmInfo.u32FbPrimaryUsed = i; //切换图层
                break;
            }
        }

        enSplitMode = pstVoInfo->szVoPrimaryGui.enSplitMode;
        pstVoFbInfo = &pstVoInfo->szVoDrmInfo.szVoFbPrimaryInfo[i];
        if(pstVoInfo->szVoPrimaryGui.enSplitMode != MEDIA_SPLIT_IR_OSD_2)
            s32Chn = 0;
        else
            s32Chn = pstVoInfo->u32ChnNum - 1;

        stGuiImage = MPP_GUI_GetImage(pstVoFbInfo->u8Vaddr, pstVoFbInfo->u32Width,
                                      pstVoFbInfo->u32Height, MPP_GUI_FMT_ARGB_8888);
        memset(stGuiImage.pbmp, 0x00, stGuiImage.Height*stGuiImage.Width*4);
        memset(&stMediaGuiDraw, 0x00, sizeof(stMediaGuiDraw));
    }

    while(pstVoInfo->bRunning)
    {
        if (BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
        {
            sleep_ms(250);
            s32Ret = mpp_vo_paint_PD_RectEdge(&stGuiImage, &stMediaGuiDraw, s32Chn, enSplitMode);
            if (SV_SUCCESS > s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_paint_PD_RectEdge[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            else if (1 == s32Ret)       /* 没有检测到行人，返回1 */
            {
                bNoPerson = SV_TRUE;
            }

            if(s32Ret == RectState)         /* 检查状态是否更新 */
            {
                bNoPerson = SV_FALSE;
            }
            else
            {
                RectState = s32Ret;
                bNoPerson = SV_TRUE;       /* 更新，则刷新画板并重新叠加ROI */
            }
        }

        if (BOARD_IsCustomer(BOARD_C_ADA32V2_201724))
        {
            bDectPdCar = mpp_vosd_GetDectState();

            if (bDectPdCar != bDectPdCar_Last)
            {
                bNoPerson = SV_TRUE;
            }
            else
            {
                bNoPerson = SV_FALSE;
            }

            bDectPdCar_Last = bDectPdCar;
        }

        if(!pstVoInfo->szVoPrimaryGui.bUpdate && !bNoPerson)
        {
            sleep_ms(100);
            continue;
        }

        pstVoInfo->szVoPrimaryGui.bUpdate = SV_FALSE;

        for(i = 0; i < DRM_FB_PRIMARY_NUM; i++)
        {
            if(pstVoInfo->u32OutHeight == pstVoInfo->szVoDrmInfo.szVoFbPrimaryInfo[i].u32Height)
            {
                pstVoInfo->szVoDrmInfo.u32FbPrimaryUsed = i; //切换图层
                break;
            }
        }

        if(i >= DRM_FB_PRIMARY_NUM)
        {
            continue;
        }
        enSplitMode = pstVoInfo->szVoPrimaryGui.enSplitMode;
        pstVoFbInfo = &pstVoInfo->szVoDrmInfo.szVoFbPrimaryInfo[i];
        if(pstVoInfo->szVoPrimaryGui.enSplitMode != MEDIA_SPLIT_IR_OSD_2)
            s32Chn = 0;
        else
            s32Chn = pstVoInfo->u32ChnNum - 1;

        stGuiImage = MPP_GUI_GetImage(pstVoFbInfo->u8Vaddr, pstVoFbInfo->u32Width,
                                      pstVoFbInfo->u32Height, MPP_GUI_FMT_ARGB_8888);
        memset(stGuiImage.pbmp, 0x00, stGuiImage.Height*stGuiImage.Width*4);
        memset(&stMediaGuiDraw, 0x00, sizeof(stMediaGuiDraw));

round:
        pstAlgExtern = &pstVoInfo->szVoPrimaryGui.stAlgExtern[s32Chn];

        if (BOARD_IsCustomer(BOARD_C_ADA32V2_201724))
        {
            if (SV_TRUE == bDectPdCar)
            {
                pstAlgExtern->stPdParam.enRoiGui = CFG_PDROI_GUI_FILL;
            }
            else
            {
                pstAlgExtern->stPdParam.enRoiGui = CFG_PDROI_GUI_LINE;
            }
        }

        switch(pstAlgExtern->enAlgType)
        {
            case ALG_PDS:
            case ALG_IR_PDS:
#if (BOARD == BOARD_HDW845V1)
                s32Ret = mpp_vo_paint_ZOOM(pstAlgExtern, &stGuiImage, &stMediaGuiDraw, s32Chn);
                if(s32Ret != SV_SUCCESS)
                {
                    print_level(SV_ERROR, "mpp_vo_paint_ZOOM failed! [err=#%x]\n", s32Ret);
                }
                break;
#endif
                s32Ret = mpp_vo_paint_PD(pstAlgExtern, &stGuiImage, &stMediaGuiDraw, s32Chn, enSplitMode);
                if(s32Ret != SV_SUCCESS)
                {
                    print_level(SV_ERROR, "mpp_vo_paint_PD failed! [err=#%x]\n", s32Ret);
                }
                break;
            case ALG_APC:
                s32Ret = mpp_vo_paint_APC(pstAlgExtern, &stGuiImage, &stMediaGuiDraw, s32Chn);
                if(s32Ret != SV_SUCCESS)
                {
                    print_level(SV_ERROR, "mpp_vo_paint_APC failed! [err=#%x]\n", s32Ret);
                }
                break;
            default:
                print_level(SV_ERROR, "there is not need to paint vo\n");
                break;
        }

#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4))
        s32Ret = mpp_vo_insert_Bitmap(&stGuiImage, &stMediaGuiDraw, s32Chn);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_VOSD_Gui_Draw failed. [err=%#x]\n", s32Ret);
        }
#endif

if (BOARD_IsCustomer(BOARD_C_ADA32V2_201368))
{
    if (m_stVoInfo.stVoCfg.bVoFlipEnable)
    {
        // 使用RGA对Primary层进行垂直翻转
        rga_buffer_t src = {0};
        rga_buffer_t dst = {0};
        IM_STATUS status;

        // 计算图像大小
        size_t frame_size = stGuiImage.Width * stGuiImage.Height * 4; // ARGB8888格式，每像素4字节
        void* flip_buf = malloc(frame_size);
        if (!flip_buf)
    	{
            print_level(SV_ERROR, "malloc flip_buf failed!");
            goto display;
        }

        // 配置源缓冲区
        src.fd = -1;  // 不使用fd
        src.vir_addr = stGuiImage.pbmp;
        src.width = stGuiImage.Width;
        src.height = stGuiImage.Height;
        src.wstride = stGuiImage.Width;
        src.hstride = stGuiImage.Height;
        src.format = RK_FORMAT_BGRA_8888;  // ARGB8888格式

        // 配置目标缓冲区
        dst.fd = -1;  // 不使用fd
        dst.vir_addr = flip_buf;
        dst.width = stGuiImage.Width;
        dst.height = stGuiImage.Height;
        dst.wstride = stGuiImage.Width;
        dst.hstride = stGuiImage.Height;
        dst.format = RK_FORMAT_BGRA_8888;  // ARGB8888格式

        // 执行垂直翻转
        status = imflip(src, dst, IM_HAL_TRANSFORM_FLIP_V);
        if (status != IM_STATUS_SUCCESS)
    	{
            //print_level(SV_ERROR, "RGA flip failed! [err=%d]", status);
            free(flip_buf);
        }
    	else
    	{
            // 把翻转后的数据拷贝回原buffer
            memcpy(stGuiImage.pbmp, flip_buf, frame_size);
            //print_level(SV_INFO, "Primary layer RGA flip success!");
        }
        free(flip_buf);
    }
}

display:
        s32Ret = MEDIA_VOSD_Gui_Draw(&stMediaGuiDraw);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_VOSD_Gui_Draw failed. [err=%#x]\n", s32Ret);
        }

        /* 配置其他通道 */
        if(pstVoInfo->szVoPrimaryGui.enSplitMode != MEDIA_SPLIT_IR_OSD_2)
        {
            if(s32Chn < pstVoInfo->u32ChnNum - 1)
            {
                s32Chn++;
                goto round;
            }
        }
        else
        {
            if(s32Chn > 0)
            {
                s32Chn--;
                goto round;
            }
        }
        s32Ret = mpp_vo_drm_Display(pstVoInfo->s32Fd, &pstVoInfo->szVoDrmInfo, 1, pstVoInfo->u32OutWidth, pstVoInfo->u32OutHeight);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mpp_vo_drm_Display failed [err=%d]\n", s32Ret);
            continue;
        }
    }
    return NULL;
}

/******************************************************************************
 * 函数功能: 配置Primary画板的属性
 * 输入参数: bGreen     绿色GUI区域使能
             bYellow    黄色GUI区域使能
             bRed       红色GUI区域使能
             s32PdGui   GUI绘制样式
             s32PdRoi   画布排布样式
             pdPoint    标定线(八个点)
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_SetPrimaryStr(VALG_EXTERN_S *pstAlgExtern)
{
    sint32 s32Ret = 0, i;
    if(pstAlgExtern == NULL)
    {
        return ERR_NULL_PTR;
    }
    for(i = 0; i < m_stVoInfo.u32ChnNum; i++)
    {
        memcpy(&m_stVoInfo.szVoPrimaryGui.stAlgExtern[i], pstAlgExtern, sizeof(VALG_EXTERN_S));
        pstAlgExtern++;
    }

    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: HDW845配置行人检测报警区域的属性
 * 输入参数: stAlarmRoi     “回”型行人检测区域
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_SetAlarmRoi(ZOOM_ALARM_ROI       stZoomAlarmRoi)
{
#if (BOARD == BOARD_HDW845V1)
    sint32 s32Ret = 0, i;

    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[0].dX = stZoomAlarmRoi.dYellowLeftX;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[0].dY = stZoomAlarmRoi.dYellowLeftY;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[1].dX = stZoomAlarmRoi.dYellowRightX;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[1].dY = stZoomAlarmRoi.dYellowRightY;

    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[2].dX = stZoomAlarmRoi.dRedLeftX;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[2].dY = stZoomAlarmRoi.dRedLeftY;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[3].dX = stZoomAlarmRoi.dRedRightX;
    m_stVoInfo.szVoPrimaryGui.stAlgExtern[0].stPdParam.astPdPoints[3].dY = stZoomAlarmRoi.dRedRightY;

    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置通道画面顺时针旋转角度
 * 输入参数: s32Chn --- VPSS通道号
             s32Rotate --- 旋转角度[0-3]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_SetChnRotate(sint32 s32Chn, SV_ROT_ANGLE_E enAngle)
{
    m_stVoInfo.enRotateAngle = enAngle;
    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 重新配置VO的分辨率
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_ReCreateChannel(VIDEO_VO_S *pstVoAttr)
{
    sint32 s32Ret, u32Fps, s32Fd;
    uint32 u32OutWidth, u32OutHeight;
    uint32 u32CrtcId, u32ConnId, u32PlaneOverlayId, u32PlanePrimaryId;
    drmModeRes *pstRes;
    drmModeConnector *pstConn;
    drmModeModeInfo szMode;
    drmModeObjectPropertiesPtr pstProps;
    drmModeAtomicReq *pstReq;
    uint32 u32property_mode_id, u32property_crtc_id, u32property_active;
    uint32 u32blob_id;

    s32Fd = m_stVoInfo.s32Fd;
    pstRes = drmModeGetResources(s32Fd);
    u32CrtcId = pstRes->crtcs[0];
    u32ConnId = pstRes->connectors[0];
    drmModeFreeResources(pstRes);

    u32Fps = pstVoAttr->u32FrmRate;
    u32OutWidth = pstVoAttr->u32OutWidth;
    u32OutHeight = pstVoAttr->u32OutHeight;

    if((u32OutWidth != 1920 && u32OutWidth != 1280) ||
       (u32Fps != 30 && u32Fps != 25))
    {
        u32OutWidth     = 1920;
        u32OutHeight    = 1080;
        u32Fps          = 30;
    }
    print_level(SV_INFO, "OUT w:%d, h:%d, fps:%d\n", u32OutWidth, u32OutHeight, u32Fps);

    pstConn = drmModeGetConnector(s32Fd, u32ConnId);
    memcpy(&szMode, &pstConn->modes[0], sizeof(drmModeModeInfo));
    for(int i=0, flag = 0; i < pstConn->count_modes; i++)
    {
        char name[128];
        drmModeModeInfoPtr tmp_m = &pstConn->modes[i];
        snprintf(name,128,"%dx%dp%d",u32OutWidth,u32OutHeight,u32Fps);
        if(strcmp(name, tmp_m->name) == 0 && tmp_m->vrefresh == u32Fps)
        {
            memcpy(&szMode, tmp_m, sizeof(drmModeModeInfo));
        }
    }

#if 0
    drmSetClientCap(s32Fd, DRM_CLIENT_CAP_ATOMIC, 1); /* 使能原子设置 */
    pstProps = drmModeObjectGetProperties(s32Fd, u32CrtcId, DRM_MODE_OBJECT_CRTC);
    drmModeFreeObjectProperties(pstProps);

    drmModeCreatePropertyBlob(s32Fd, &szMode,sizeof(drmModeModeInfo), &u32blob_id);
    pstReq = drmModeAtomicAlloc();
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_mode_id, u32blob_id); /* 修改视频输出制式 */
    drmModeAtomicCommit(s32Fd, pstReq, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
    drmModeAtomicFree(pstReq);
    drmModeDestroyPropertyBlob(s32Fd, u32blob_id);
#endif

    drmSetClientCap(s32Fd, DRM_CLIENT_CAP_ATOMIC, 1);
    pstProps = drmModeObjectGetProperties(s32Fd, u32ConnId, DRM_MODE_OBJECT_CONNECTOR);
    u32property_crtc_id = get_property_id(s32Fd, pstProps, "CRTC_ID");
    drmModeFreeObjectProperties(pstProps);

    pstProps = drmModeObjectGetProperties(s32Fd, u32CrtcId, DRM_MODE_OBJECT_CRTC);
    u32property_active = get_property_id(s32Fd, pstProps, "ACTIVE");
    u32property_mode_id = get_property_id(s32Fd, pstProps, "MODE_ID");
    drmModeFreeObjectProperties(pstProps);

    drmModeCreatePropertyBlob(s32Fd, &szMode,sizeof(drmModeModeInfo), &u32blob_id);
    pstReq = drmModeAtomicAlloc();
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_active, 1);
    drmModeAtomicAddProperty(pstReq, u32CrtcId, u32property_mode_id, u32blob_id);
    drmModeAtomicAddProperty(pstReq, u32ConnId, u32property_crtc_id, u32CrtcId);
    drmModeAtomicCommit(s32Fd, pstReq, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
    drmModeAtomicFree(pstReq);
    drmModeDestroyPropertyBlob(s32Fd, u32blob_id);

    m_stVoInfo.u32Fps = u32Fps;
    m_stVoInfo.u32OutWidth = u32OutWidth;
    m_stVoInfo.u32OutHeight = u32OutHeight;
    m_stVoInfo.bOsdEnable = pstVoAttr->bOsdEnable;
    m_stVoInfo.szVoPrimaryGui.enSplitMode = pstVoAttr->enVoSplitMode;
    m_stVoInfo.stVoCfg.bVoFlipEnable = pstVoAttr->bVoFlipEnable;  //vo翻转使能
    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;
    memcpy(&m_stVoInfo.stVoCfg, pstVoAttr, sizeof(VIDEO_VO_S));

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制纵向排布
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_bottom(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    int i, j, k;
    sint32 s32Ret;
    uint16 u16mask;
    SV_BOOL bRoiEnable[3];
    MPP_GUI_POINT_S stPoints[8], stPointZones[2];
    MPP_GUI_COLOR stColor[3], stTmpColor;
    MEDIA_GUI_LINE_S stGuiLine;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;

    stColor[0].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;

#if (BOARD == BOARD_ADA32IR)
    stColor[0].u32color = GUI_COLOR_GREEN & 0x2fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x2fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x2fffffff;
#endif
    if (BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        stColor[0].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stColor[1].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;
    }

    bRoiEnable[0] = pstAlgExtern->stPdParam.bPdRoiGreen;
    bRoiEnable[1] = pstAlgExtern->stPdParam.bPdRoiYellow;
    bRoiEnable[2] = pstAlgExtern->stPdParam.bPdRoiRed;

    for(i = 0; i < 3; i++)
    {
        stTmpColor = stColor[i];
#if !(BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0xff000000;
#elif (BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0x1f000000;
#endif
        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;

        if(bRoiEnable[i] == SV_FALSE)
            continue;

        stPoints[0].x = pstAlgExtern->stPdParam.astPdPoints[0 + i].dX;
        stPoints[0].y = pstAlgExtern->stPdParam.astPdPoints[0 + i].dY;
        stPoints[1].x = pstAlgExtern->stPdParam.astPdPoints[1 + i].dX;
        stPoints[1].y = pstAlgExtern->stPdParam.astPdPoints[1 + i].dY;
        stPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[5 + i].dX;
        stPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[5 + i].dY;
        stPoints[3].x = pstAlgExtern->stPdParam.astPdPoints[4 + i].dX;
        stPoints[3].y = pstAlgExtern->stPdParam.astPdPoints[4 + i].dY;


        for(j = 0; j < 4; j++)
        {
            stGuiLine.x1 = stPoints[j].x;
            stGuiLine.y1 = stPoints[j].y;
            stGuiLine.x2 = stPoints[(j+1)%4].x;
            stGuiLine.y2 = stPoints[(j+1)%4].y;
            stGuiLine.color = stTmpColor.u32color;
            stGuiLine.stick = 4;
#if (BOARD == BOARD_ADA32IR)
            if (m_stVoInfo.bIrCvbs == SV_TRUE)
                stGuiLine.stick = (s32Chn == 1) ? 10 : 10;
            else if (m_stVoInfo.bIrCvbs == SV_FALSE)
                stGuiLine.stick = s32Chn == 1 ? 1 : 2;
#endif
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
        }

        if(m_stVoInfo.bOsdEnable != SV_TRUE)
        {
            continue;
        }


#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_ADA32IR)
#if (BOARD == BOARD_ADA32IR)
        if (m_stVoInfo.bIrCvbs != SV_FALSE)
            continue;
#endif
        for(k = 0; k < 4; k++)
        {
            stPoints[k] = ROT(stPoints[k]);
        }
        s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stTmpColor, 4 * 2);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
#endif

        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
        {
            stTmpColor = stColor[i];
            s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stTmpColor);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
            }
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制横向排布
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_left_right(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    int i, j, k;
    sint32 s32Ret;
    uint16 u16mask;
    float dx = 0.005;
    SV_BOOL bRoiEnable[3];
    MPP_GUI_POINT_S stPoints[8], stPointZones[2];
    MPP_GUI_COLOR stColor[3], stTmpColor;
    MEDIA_GUI_LINE_S stGuiLine;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;


    stColor[0].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;
#if (BOARD == BOARD_ADA32IR)
    stColor[0].u32color = GUI_COLOR_GREEN & 0x2fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x2fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x2fffffff;
#endif
    if (BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        stColor[0].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stColor[1].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;
    }

    bRoiEnable[0] = pstAlgExtern->stPdParam.bPdRoiGreen;
    bRoiEnable[1] = pstAlgExtern->stPdParam.bPdRoiYellow;
    bRoiEnable[2] = pstAlgExtern->stPdParam.bPdRoiRed;

    for(i = 0; i < 3; i++)
    {
        SV_BOOL bTmpEnable = pstAlgExtern->stPdParam.enRoiStyle == CFG_PDROI_LEFT ? bRoiEnable[2-i] : bRoiEnable[i]; //区域颜色反转
        stTmpColor = pstAlgExtern->stPdParam.enRoiStyle == CFG_PDROI_LEFT ? stColor[2-i] : stColor[i]; //区域颜色反转
#if !(BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0xff000000;
#elif (BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0x1f000000;
#endif
        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;

        if(bTmpEnable == SV_FALSE)
            continue;

        stPoints[0].x = pstAlgExtern->stPdParam.astPdPoints[4+i].dX;
        stPoints[0].y = pstAlgExtern->stPdParam.astPdPoints[4+i].dY;
        stPoints[1].x = pstAlgExtern->stPdParam.astPdPoints[5+i].dX;
        stPoints[1].y = pstAlgExtern->stPdParam.astPdPoints[5+i].dY;
        stPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[1+i].dX;
        stPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[1+i].dY;
        stPoints[3].x = pstAlgExtern->stPdParam.astPdPoints[0+i].dX;
        stPoints[3].y = pstAlgExtern->stPdParam.astPdPoints[0+i].dY;
        for(j = 0; j < 4; j++)
        {
            stGuiLine.x1 = stPoints[j].x;
            stGuiLine.y1 = stPoints[j].y;
            stGuiLine.x2 = stPoints[(j+1)%4].x;
            stGuiLine.y2 = stPoints[(j+1)%4].y;
            stGuiLine.color = stTmpColor.u32color;
            stGuiLine.stick = 4;
#if (BOARD == BOARD_ADA32IR)
            if (m_stVoInfo.bIrCvbs == SV_TRUE)
                stGuiLine.stick = (s32Chn == 1) ? 10 : 10;
            else if (m_stVoInfo.bIrCvbs == SV_FALSE)
                stGuiLine.stick = s32Chn == 1 ? 1 : 2;
#endif
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
        }

        if(m_stVoInfo.bOsdEnable != SV_TRUE)
        {
            continue;
        }


#if (BOARD == BOARD_ADA32V2 || (BOARD == BOARD_ADA32C4) || BOARD == BOARD_ADA32IR)
#if (BOARD == BOARD_ADA32IR)
        if (m_stVoInfo.bIrCvbs != SV_FALSE)
            continue;
#endif
        for(k = 0; k < 4; k++)
        {
            stPoints[k] = ROT(stPoints[k]);
        }
        s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stTmpColor, 4 * 2);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
#endif

        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
        {
            stTmpColor = pstAlgExtern->stPdParam.enRoiStyle == CFG_PDROI_LEFT ? stColor[2-i] : stColor[i]; //区域颜色反转
            s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stTmpColor);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
            }
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制半圆排布
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_semiccircle(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    int i, j, radius, radius_ir;
    sint32 s32Ret;
    uint16 u16mask;
    SV_BOOL bRoiEnable[3];
    MPP_GUI_POINT_S stPoints[8], stPointZones[2], stPoint_ir[1];
    MPP_GUI_COLOR stColor[3], stTmpColor;
    MEDIA_GUI_CIRCLE_S stGuiCircle;
    MEDIA_GUI_LINE_S stGuiLine;
    MPP_GUI_CIRCLE_PART enVoPart = MPP_GUI_CIRCLE_UP;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;

    stColor[0].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;
#if (BOARD == BOARD_ADA32IR)
    stColor[0].u32color = GUI_COLOR_GREEN & 0x2fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x2fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x2fffffff;
#endif
    if(BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        stColor[0].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stColor[1].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;
    }

    bRoiEnable[0] = pstAlgExtern->stPdParam.bPdRoiGreen;
    bRoiEnable[1] = pstAlgExtern->stPdParam.bPdRoiYellow;
    bRoiEnable[2] = pstAlgExtern->stPdParam.bPdRoiRed;

    for(i = 0; i < 3; i++)
    {
        stTmpColor = stColor[i];
#if !(BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0xff000000;
#elif (BOARD == BOARD_ADA32IR)
        stTmpColor.u32color |= 0xff000000;
#endif
        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;

        if(bRoiEnable[i] == SV_FALSE)
            continue;

        stPoints[0].x = min(0.999, pstAlgExtern->stPdParam.astPdPoints[0].dX);
        stPoints[0].y = min(0.999, pstAlgExtern->stPdParam.astPdPoints[0].dY);

        stPoints[1].x = pstAlgExtern->stPdParam.astPdPoints[1].dX;
        stPoints[1].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;
        stPoints[7-1].x = 2*pstAlgExtern->stPdParam.astPdPoints[0].dX - stPoints[1].x;
        stPoints[7-1].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;

        stPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[2].dX;
        stPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;
        stPoints[7-2].x = 2*pstAlgExtern->stPdParam.astPdPoints[0].dX - stPoints[2].x;
        stPoints[7-2].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;

        stPoints[3].x = pstAlgExtern->stPdParam.astPdPoints[3].dX;
        stPoints[3].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;
        stPoints[7-3].x = 2*pstAlgExtern->stPdParam.astPdPoints[0].dX - stPoints[3].x;
        stPoints[7-3].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;

        if(stPoints[0].y - (stPoints[0].x - stPoints[i+1].x) < 0) /* 半圆超出范围，为防止崩溃直接跳出 */
        {
            continue;
        }

        radius = (stPoints[0].x - stPoints[i+1].x) * pstGuiImage->Width; /* 绿 黄 红 半径 */
        if(enAngle == SV_ROTATION_90 || enAngle == SV_ROTATION_270)
        {
            radius = (stPoints[0].x - stPoints[i+1].x) * pstGuiImage->Height; /* 绿 黄 红 半径 */
        }
        radius = (radius + 0x01) & 0xfffffffe;
        /* 绘制圆形的上半部分 */
        for(int k = 0; k < 4; k++)
        {
            int radius_tmp = radius + k;
#if (BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4))
            if(m_stVoInfo.bOsdEnable == SV_TRUE)
            {
                MPP_GUI_PAINT_CIRCLE_S(pstGuiImage, ROT(stPoints[0]), stTmpColor, radius_tmp, PART(enVoPart));    /* 绘制半圆 */
            }
#endif
            stGuiCircle.x = stPoints[0].x;
            stGuiCircle.y = stPoints[0].y;
            stGuiCircle.color = stTmpColor.u32color;
            stGuiCircle.part = MPP_GUI_CIRCLE_UP;
            stGuiCircle.radius = 1.0 * (radius_tmp) / pstGuiImage->Width;
            if(enAngle == SV_ROTATION_90 || enAngle == SV_ROTATION_270)
            {
                stGuiCircle.radius = 1.0 * (radius_tmp) / pstGuiImage->Height;
            }
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_CIRCLE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiCircle);    /* 提交绘制半圆请求 */
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
        }
#if (BOARD == BOARD_ADA32IR)
        if (m_stVoInfo.bIrCvbs == SV_FALSE && m_stVoInfo.bOsdEnable == SV_TRUE)
        {
            radius_ir = (stPoints[0].x - stPoints[i+1].x) * pstGuiImage->Width;
            float fa = radius_ir*1.0/pstGuiImage->Width;
            float fb = radius_ir*1.0/pstGuiImage->Height;
            stPoint_ir[0].x = stPoints[0].x;
            stPoint_ir[0].y = stPoints[0].y;
            s32Ret = mpp_vo_Mapping(stPoint_ir, stPlitMode, s32Chn, 1);
            MPP_GUI_POINT_S stLenPoint_ir[1] = {0};
            stLenPoint_ir[0].x = fa;
            stLenPoint_ir[0].y = fb;
            mpp_vo_MappingLen(stLenPoint_ir, stPlitMode, s32Chn, 1);
            float stick = 0.01;
            if (stPlitMode == MEDIA_SPLIT_IR_OSD)
                stick = (s32Chn == 1) ? 0.002 : 0.004;
            else if (stPlitMode == MEDIA_SPLIT_IR_OSD_2)
                stick = (s32Chn == 1) ? 0.004 : 0.002;
            else if (stPlitMode == MEDIA_SPLIT_ONE)
                stick = (s32Chn == 1) ? 0.002 : 0.004;
            else if (stPlitMode == MEDIA_SPLIT_IR_ONE)
                stick = (s32Chn == 1) ? 0.004 : 0.002;
            else if (stPlitMode == MEDIA_SPLIT_TWO)
                stick = (s32Chn == 1) ? 0.003 : 0.003;
            else if (stPlitMode == MEDIA_SPLIT_IR_FIVE_1)
                stick = (s32Chn == 1) ? 0.002 : 0.003;
            else if (stPlitMode == MEDIA_SPLIT_IR_FIVE_2)
                stick = (s32Chn == 1) ? 0.003 : 0.002;
            s32Ret = MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, stPoint_ir[0], stTmpColor, stLenPoint_ir[0].x + stick , stLenPoint_ir[0].y + stick , stLenPoint_ir[0].x, stLenPoint_ir[0].y, MPP_GUI_CIRCLE_UP); //stick浠ｈ〃鐨勬槸绾跨殑绮楃粏锛岃繖閲屾槸閫氳繃鐢讳袱涓～鍏呯殑鍗婂渾鍘绘嬁浠栦滑涔嬮棿鐨勭┖闅欎綔涓虹嚎娈?
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MPP_GUI_FILL_CIRCLE_S failed. [err=%#x]\n", s32Ret);
            }
        }
#endif

        /* 绘制半圆下边缘 */
#if (BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA47V1 || (BOARD == BOARD_ADA32C4))
        if(m_stVoInfo.bOsdEnable == SV_TRUE)
        {
            MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[i+1]), ROT(stPoints[i+2]), stTmpColor, 4);
            MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[7-(i+1)]), ROT(stPoints[7-(i+2)]), stTmpColor, 4);
        }
#endif
        stGuiLine.x1 = stPoints[i+1].x;
        stGuiLine.y1 = stPoints[i+1].y;
        stGuiLine.x2 = stPoints[i+2].x;
        stGuiLine.y2 = stPoints[i+2].y;
        stGuiLine.color = stTmpColor.u32color;
        stGuiLine.stick = 4;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
#if (BOARD == BOARD_ADA32IR)
        if (m_stVoInfo.bIrCvbs == SV_FALSE && m_stVoInfo.bOsdEnable == SV_TRUE)
        {
            MPP_GUI_POINT_S stPoint1, stPoint2;
            stPoint1.x = stPoints[i+1].x;
            stPoint1.y = stPoints[i+1].y;
            stPoint2.x = stPoints[i+2].x;
            stPoint2.y = stPoints[i+2].y;
            mpp_vo_Mapping(&stPoint1, stPlitMode, s32Chn, 1);
            mpp_vo_Mapping(&stPoint2, stPlitMode, s32Chn, 1);
            MPP_GUI_PAINT_LINE_S(pstGuiImage, stPoint1, stPoint2, stTmpColor, 4);
        }
#endif

        stGuiLine.x1 = stPoints[7-(i+1)].x;
        stGuiLine.y1 = stPoints[7-(i+1)].y;
        stGuiLine.x2 = stPoints[7-(i+2)].x;
        stGuiLine.y2 = stPoints[7-(i+2)].y;
        stGuiLine.color = stTmpColor.u32color;
        stGuiLine.stick = 6;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
#if (BOARD == BOARD_ADA32IR)
        if (m_stVoInfo.bIrCvbs == SV_FALSE && m_stVoInfo.bOsdEnable == SV_TRUE)
        {
            MPP_GUI_POINT_S stPoint1, stPoint2;
            stPoint1.x = stPoints[7-(i+1)].x;
            stPoint1.y = stPoints[7-(i+1)].y;
            stPoint2.x = stPoints[7-(i+2)].x;
            stPoint2.y = stPoints[7-(i+2)].y;
            mpp_vo_Mapping(&stPoint1, stPlitMode, s32Chn, 1);
            mpp_vo_Mapping(&stPoint2, stPlitMode, s32Chn, 1);
            MPP_GUI_PAINT_LINE_S(pstGuiImage, stPoint1, stPoint2, stTmpColor, 4);
        }
#endif

        if(m_stVoInfo.bOsdEnable == SV_TRUE && pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
        {
#if (BOARD != BOARD_ADA32IR)
            stTmpColor = stColor[i];
            s32Ret = MPP_GUI_FILL_CIRCLE_S(pstGuiImage, ROT(stPoints[0]), stTmpColor, radius, PART(enVoPart)); /* 填充半圆 */
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MPP_GUI_FILL_CIRCLE_S failed. [err=%#x]\n", s32Ret);
            }
#else
            if (m_stVoInfo.bIrCvbs == SV_FALSE)
            {
                stTmpColor = stColor[i];
                radius = (stPoints[0].x - stPoints[i+1].x) * pstGuiImage->Width; /* 绿 黄 红 半径 */
                float fa = radius*1.0/pstGuiImage->Width;
                float fb = radius*1.0/pstGuiImage->Height;
                s32Ret = mpp_vo_Mapping(stPoints, stPlitMode, s32Chn, 1);
                MPP_GUI_POINT_S stLenPoint[1] = {0};
                stLenPoint[0].x = fa;
                stLenPoint[0].y = fb;

                mpp_vo_MappingLen(stLenPoint, stPlitMode, s32Chn, 1);
                s32Ret = MPP_GUI_FILL_ELLIPSE_S(pstGuiImage,stPoints[0],stTmpColor, stLenPoint[0].x , stLenPoint[0].y,0 , 0, MPP_GUI_CIRCLE_UP); /* 填充半圆 */
                if (SV_SUCCESS != s32Ret)
                {
                    print_level(SV_ERROR, "MPP_GUI_FILL_CIRCLE_S failed. [err=%#x]\n", s32Ret);
                }
            }
#endif
        }

    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制纵向排布底部为椭圆
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_ellipse(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{

    int i, j;
    sint32 s32Ret;
    uint16 u16mask;
    SV_BOOL bRoiEnable[3];
    float fA, fB, eps = 0.005;
    float fAR, fBR; /* 旋转后的长轴和短轴 */
    MPP_GUI_POINT_S stPoints[8], stPointZones[2];
    MPP_GUI_COLOR stColor[3], stBColor[4], stTmpColor;
    MEDIA_GUI_LINE_S stGuiLine;
    MEDIA_GUI_ELLIPSE_S stGuiEllpse;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;


    stColor[0].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stColor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;

    stBColor[0].u32color = GUI_COLOR_NONE;
    stBColor[1].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stBColor[2].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stBColor[3].u32color = GUI_COLOR_RED & 0x3fffffff;
    if(BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        stColor[0].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stColor[1].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;

        stBColor[0].u32color = GUI_COLOR_NONE;
        stBColor[1].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stBColor[2].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stBColor[3].u32color = GUI_COLOR_RED & 0x3fffffff;
    }


    bRoiEnable[0] = pstAlgExtern->stPdParam.bPdRoiGreen;
    bRoiEnable[1] = pstAlgExtern->stPdParam.bPdRoiYellow;
    bRoiEnable[2] = pstAlgExtern->stPdParam.bPdRoiRed;

    for(i = 0; i < 3; i++)
    {
        stTmpColor = stColor[i];
        stTmpColor.u32color |= 0xff000000;

        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;

        if(bRoiEnable[i] == SV_FALSE)
            continue;

        stPoints[0].x = pstAlgExtern->stPdParam.astPdPoints[0 + i].dX;
        stPoints[0].y = pstAlgExtern->stPdParam.astPdPoints[0 + i].dY;
        stPoints[1].x = pstAlgExtern->stPdParam.astPdPoints[1 + i].dX;
        stPoints[1].y = pstAlgExtern->stPdParam.astPdPoints[1 + i].dY;
        stPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[5 + i].dX;
        stPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[5 + i].dY;
        stPoints[3].x = pstAlgExtern->stPdParam.astPdPoints[4 + i].dX;
        stPoints[3].y = pstAlgExtern->stPdParam.astPdPoints[4 + i].dY;


        stGuiLine.color = stTmpColor.u32color;
        stGuiLine.stick = 4;

        stGuiLine.x1 = stPoints[0].x;
        stGuiLine.y1 = stPoints[0].y;
        stGuiLine.x2 = stPoints[1].x;
        stGuiLine.y2 = stPoints[1].y;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }


        stGuiLine.x1 = stPoints[2].x;
        stGuiLine.y1 = stPoints[2].y;
        stGuiLine.x2 = stPoints[3].x;
        stGuiLine.y2 = stPoints[3].y;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }

        if(i == 2)
        {
            stGuiLine.x1 = stPoints[1].x;
            stGuiLine.y1 = stPoints[1].y;
            stGuiLine.x2 = stPoints[2].x;
            stGuiLine.y2 = stPoints[2].y;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
        }


        if(m_stVoInfo.bOsdEnable != SV_TRUE)
        {
            continue;
        }

        s32Ret = MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[0]), ROT(stPoints[1]), stTmpColor, 4 * 2);
        s32Ret = MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[2]), ROT(stPoints[3]), stTmpColor, 4 * 2);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }

        if(i == 2)
        {
            s32Ret = MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[1]), ROT(stPoints[2]), stTmpColor, 4 * 2);
        }

        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
        {
            stTmpColor = stColor[i];
            for(j = 0; j < 4; j++)
            {
                stPoints[j] = ROT(stPoints[j]);
            }
            s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stTmpColor);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
            }
        }
    }

    for(i = 2; i >= 0; i--)
    {
        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;


        MPP_GUI_CIRCLE_PART part = MPP_GUI_CIRCLE_DOWN;
        stTmpColor = stColor[i];
        stTmpColor.u32color |= 0xff000000;

        stPoints[0].x = (pstAlgExtern->stPdParam.astPdPoints[0 + i].dX + pstAlgExtern->stPdParam.astPdPoints[4 + i].dX) / 2;
        stPoints[0].y = (pstAlgExtern->stPdParam.astPdPoints[0 + i].dY + pstAlgExtern->stPdParam.astPdPoints[4 + i].dY) / 2;
        fA = (pstAlgExtern->stPdParam.astPdPoints[4 + i].dX - pstAlgExtern->stPdParam.astPdPoints[0 + i].dX) / 2;
        fB = pstAlgExtern->stPdParam.fEllipseB[i];
        if(fB < 0)
        {
            fB = - fB;
            part = MPP_GUI_CIRCLE_UP;
        }
        fAR = (enAngle == SV_ROTATION_90 || enAngle == SV_ROTATION_270) ? fB : fA;    // 长轴和短轴互换
        fBR = (enAngle == SV_ROTATION_90 || enAngle == SV_ROTATION_270) ? fA : fB;    // 长轴和短轴互换

        if(fB < 0.002)
        {
            stPoints[1].x = stPoints[0].x - fA;
            stPoints[1].y = stPoints[0].y;
            stPoints[2].x = stPoints[0].x + fA;
            stPoints[2].y = stPoints[0].y;
            if (m_stVoInfo.bOsdEnable == SV_TRUE)
                MPP_GUI_PAINT_LINE_S(pstGuiImage, ROT(stPoints[1]), ROT(stPoints[2]), stTmpColor, 4*2);

            stGuiLine.x1 = stPoints[1].x;
            stGuiLine.y1 = stPoints[1].y;
            stGuiLine.x2 = stPoints[2].x;
            stGuiLine.y2 = stPoints[2].y;
            stGuiLine.color = stColor[i].u32color;
            stGuiLine.stick = 4;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
            continue;
        }


        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL && m_stVoInfo.bOsdEnable == SV_TRUE)
        {
            if(part == MPP_GUI_CIRCLE_DOWN)
            {
                if( i-1 < 0 || !bRoiEnable[i-1])
                    MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, ROT(stPoints[0]), stBColor[0], fAR, fBR, 0, 0, PART(part));
                else
                    MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, ROT(stPoints[0]), stBColor[i], fAR, fBR, 0, 0, PART(part));
            }
            else
            {
                if (!bRoiEnable[i])
                    MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, ROT(stPoints[0]), stBColor[0], fAR, fBR, 0, 0, PART(part));
                else
                    MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, ROT(stPoints[0]), stBColor[i+1], fAR, fBR, 0, 0, PART(part));
            }
        }

        for(int j = -1; j <=0; j++)
        {
            if(i+j < 0 || i+j > 2)
                continue;

            if(bRoiEnable[i+j] != SV_TRUE)
                continue;

            stTmpColor = stColor[i+j];
            stTmpColor.u32color |= 0xff000000;
            if (m_stVoInfo.bOsdEnable == SV_TRUE)
                MPP_GUI_FILL_ELLIPSE_S(pstGuiImage, ROT(stPoints[0]), stTmpColor, fAR, fBR, fAR - eps, fBR - eps, PART(part));

            stGuiEllpse.x = stPoints[0].x;
            stGuiEllpse.y = stPoints[0].y;
            stGuiEllpse.A = fA;
            stGuiEllpse.B = fB;
            stGuiEllpse.a = fA - eps;
            stGuiEllpse.b = fB - eps;
            stGuiEllpse.color = stColor[i+j].u32color;
            stGuiEllpse.part = part;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_FILL_ELLIPSE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiEllpse);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
            }
        }
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 俯视型"回"型区域
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_ZOOM(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn)
{
    int i, j, k;
    sint32 s32Ret;
    uint16 u16mask;
    float dx = 0.005;
    SV_BOOL bRoiEnable[3];
    MEDIA_GUI_RECT_S stRect;
    MPP_GUI_POINT_S stYellowPoints[4], stRedPoints[4], stPointZones[2];
    MPP_GUI_COLOR stYellowColor = {0};
    MPP_GUI_COLOR stRedColor = {0};
    MPP_GUI_COLOR stTmpColor = {0};
    MEDIA_GUI_LINE_S stGuiLine;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;
    MEDIA_GUI_NULL_S stGuiNull;

    stYellowColor.u32color = GUI_COLOR_YELLOW & 0x01ffffff;
    stRedColor.u32color = GUI_COLOR_RED & 0x01ffffff;

    for (int i = 0; i < 12; i ++)
    {
        print_level(SV_ERROR, "point : %f, %f\r\n", pstAlgExtern->stPdParam.astPdPoints[i].dX, pstAlgExtern->stPdParam.astPdPoints[i].dY);
    }
    u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_CLEAR);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiNull);

    if (!pstAlgExtern->bAlgEnable)
        return SV_SUCCESS;
//    pstAlgExtern->stPdParam.astPdPoints[0].dX = 0.200;
//    pstAlgExtern->stPdParam.astPdPoints[0].dY = 0.200;
//    pstAlgExtern->stPdParam.astPdPoints[1].dX = 0.700;
//    pstAlgExtern->stPdParam.astPdPoints[1].dY = 0.200;
//    pstAlgExtern->stPdParam.astPdPoints[2].dX = 0.700;
//    pstAlgExtern->stPdParam.astPdPoints[2].dY = 0.700;
//    pstAlgExtern->stPdParam.astPdPoints[3].dX = 0.200;
//    pstAlgExtern->stPdParam.astPdPoints[3].dY = 0.700;
//
//    pstAlgExtern->stPdParam.astPdPoints[4].dX = 0.300;
//    pstAlgExtern->stPdParam.astPdPoints[4].dY = 0.300;
//    pstAlgExtern->stPdParam.astPdPoints[5].dX = 0.600;
//    pstAlgExtern->stPdParam.astPdPoints[5].dY = 0.300;
//    pstAlgExtern->stPdParam.astPdPoints[6].dX = 0.600;
//    pstAlgExtern->stPdParam.astPdPoints[6].dY = 0.600;
//    pstAlgExtern->stPdParam.astPdPoints[7].dX = 0.300;
//    pstAlgExtern->stPdParam.astPdPoints[7].dY = 0.600;

    stYellowPoints[0].x = pstAlgExtern->stPdParam.astPdPoints[0].dX;
    stYellowPoints[0].y = pstAlgExtern->stPdParam.astPdPoints[0].dY;
    stYellowPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[1].dX;
    stYellowPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[1].dY;

    stYellowPoints[1].x = stYellowPoints[0].x;
    stYellowPoints[1].y = stYellowPoints[2].y;
    stYellowPoints[3].x = stYellowPoints[2].x;
    stYellowPoints[3].y = stYellowPoints[0].y;



    stRedPoints[0].x = pstAlgExtern->stPdParam.astPdPoints[2].dX;
    stRedPoints[0].y = pstAlgExtern->stPdParam.astPdPoints[2].dY;
    stRedPoints[2].x = pstAlgExtern->stPdParam.astPdPoints[3].dX;
    stRedPoints[2].y = pstAlgExtern->stPdParam.astPdPoints[3].dY;

    stRedPoints[1].x = stRedPoints[0].x;
    stRedPoints[1].y = stRedPoints[2].y;
    stRedPoints[3].x = stRedPoints[2].x;
    stRedPoints[3].y = stRedPoints[0].y;

    if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
        return SV_SUCCESS;


    for(j = 0; j < 4; j++)
    {
        stGuiLine.x1 = stRedPoints[j].x;
        stGuiLine.y1 = stRedPoints[j].y;
        stGuiLine.x2 = stRedPoints[(j+1) % 4].x;
        stGuiLine.y2 = stRedPoints[(j+1) % 4].y;
        stGuiLine.color = stRedColor.u32color;
        stGuiLine.stick = 4;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }
    }

    for(j = 0; j < 4; j++)
    {
        stGuiLine.x1 = stYellowPoints[j].x;
        stGuiLine.y1 = stYellowPoints[j].y;
        stGuiLine.x2 = stYellowPoints[(j+1) % 4].x;
        stGuiLine.y2 = stYellowPoints[(j+1) % 4].y;
        stGuiLine.color = stYellowColor.u32color;
        stGuiLine.stick = 4;
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }
    }

    if(m_stVoInfo.bOsdEnable != SV_TRUE)
    {
        return SV_SUCCESS;
    }

    for(k = 0; k < 4; k++)
    {
        stYellowPoints[k] = ROT(stYellowPoints[k]);
    }

    for(k = 0; k < 4; k++)
    {
        stRedPoints[k] = ROT(stRedPoints[k]);
    }

    s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stYellowPoints, 4, stYellowColor, 4 * 2);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
    }

    s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stRedPoints, 4, stRedColor, 4 * 2);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
    }

    if (pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
    {
        stTmpColor = stYellowColor;
        stTmpColor.u32color |= 0x1f000000;
        s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stYellowPoints, 4, stTmpColor);
        if(s32Ret != SV_SUCCESS)
        {
          print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }

        stTmpColor = stRedColor;
        stTmpColor.u32color |= 0x1f000000;
        s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stRedPoints, 4, stTmpColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
    }


    return SV_SUCCESS;
}



/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制镂空区域
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_insert_Bitmap(MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn)
{
    sint32 s32Ret;
    uint16 u16mask;
    MEDIA_GUI_BITMAP_S stGuiBitmap;

    stGuiBitmap.bScale = SV_TRUE;
    stGuiBitmap.u32width    = pstGuiImage->Width;
    stGuiBitmap.u32Height   = pstGuiImage->Height;
    stGuiBitmap.ptr         = pstGuiImage->pbmp;

    u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_PASTE_PIC);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiBitmap);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
    }

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制镂空区域
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_hollow(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    int i;
    sint32 s32Ret;
    uint16 u16mask;
    MPP_GUI_COLOR stTmpColor;
    MEDIA_GUI_RECT_S stGuiRect;
    MPP_GUI_POINT_S p[2];   /* 镂空矩形点 */
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;
    float xmin, xmax, ymin, ymax;
    MPP_GUI_POINT_S stPoints[10];
    MEDIA_GUI_LINE_S stGuiLine;

    xmin = pstAlgExtern->stPdParam.astPdPoints[8].dX;
    xmax = pstAlgExtern->stPdParam.astPdPoints[8].dX;;
    ymin = pstAlgExtern->stPdParam.astPdPoints[8].dY;
    ymax = pstAlgExtern->stPdParam.astPdPoints[8].dY;
    for(i = 0; i < 4; i++)
    {
        xmin = min(xmin, pstAlgExtern->stPdParam.astPdPoints[8+i].dX);
        xmax = max(xmax, pstAlgExtern->stPdParam.astPdPoints[8+i].dX);
        ymin = min(ymin, pstAlgExtern->stPdParam.astPdPoints[8+i].dY);
        ymax = max(ymax, pstAlgExtern->stPdParam.astPdPoints[8+i].dY);
    }

    p[0].x = xmin;
    p[0].y = ymin;
    p[1].x = xmax;
    p[1].y = ymax;


    for (i = 0; i < 10; i++)
    {
        stPoints[i].x = pstAlgExtern->stPdParam.astPdHollowPoints[9 - i].dX;
        stPoints[i].y = pstAlgExtern->stPdParam.astPdHollowPoints[9 - i].dY;
    }

    /* 位置出现错乱时交换位置 */
    if (p[0].x > p[1].x)
    {
        float tmp;
        tmp = p[0].x;
        p[0].x = p[1].x;
        p[1].x = tmp;

        tmp = p[0].y;
        p[0].y = p[1].y;
        p[1].y = tmp;
    }

#if 0
    stGuiRect.x1 = p[0].x;
    stGuiRect.y1 = p[0].y;
    stGuiRect.x2 = p[1].x;
    stGuiRect.y2 = p[1].y;
    stGuiRect.stick = 4;
    stGuiRect.color = GUI_COLOR_WHITE;
    u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
    }
#else
    for(sint32 i = 0; i < 10; i++)
    {
        if (i < 9)
        {
            stGuiLine.x1 = stPoints[i].x;
            stGuiLine.y1 = stPoints[i].y;
            stGuiLine.x2 = stPoints[i+1].x;
            stGuiLine.y2 = stPoints[i+1].y;
        }
        else
        {
            stGuiLine.x1 = stPoints[9].x;
            stGuiLine.y1 = stPoints[9].y;
            stGuiLine.x2 = stPoints[0].x;
            stGuiLine.y2 = stPoints[0].y;
        }

        stGuiLine.color = GUI_COLOR_WHITE;
        stGuiLine.stick = 4;

        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }
    }
#endif

    if (m_stVoInfo.bOsdEnable && pstAlgExtern->stPdParam.enRoiGui != CFG_PDROI_GUI_HIDE)
    {
        stTmpColor.u32color = GUI_COLOR_WHITE;
        //s32Ret = MPP_GUI_PAINT_RECT_S(pstGuiImage, RECT_1(p[0],p[1]), RECT_2(p[0],p[1]), stTmpColor, 4 * 2);
        MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 10, stTmpColor, 8);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S failed. [err=%#x]\n", s32Ret);
        }

        stTmpColor.u32color = GUI_COLOR_NONE;
        //s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, RECT_1(p[0],p[1]), RECT_2(p[0],p[1]), stTmpColor);
        s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S_2(pstGuiImage, stPoints, 10, stTmpColor);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S_2 failed. [err=%#x]\n", s32Ret);
        }
    }

    return SV_SUCCESS;
}

#if 0

#define BW 64
#define BH 36

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制镂空区域
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_drawBoard(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    sint32 s32Ret;
    const int w = BW;
    const int h = BH;

    int i, j;
    float xbias = 1.0 / w;
    float ybias = 1.0 / h;
    float xeps = 0.001;
    float yeps = 0.002;
    float upleft_x = 0;
    float upleft_y = 0;
    char center, up, down, left, right;
    MPP_GUI_COLOR stLineColor[3];
    MPP_GUI_COLOR stFillColor[3];
    MEDIA_GUI_LINE_S stGuiLine;
    MEDIA_GUI_RECT_S stGuiRect;
    uint16 u16mask;
    MPP_GUI_POINT_S point1, point2;


    stLineColor[0].u32color = GUI_COLOR_L_YELLOW;
    stLineColor[1].u32color = GUI_COLOR_L_YELLOW;
    stLineColor[2].u32color = GUI_COLOR_RED;

    stFillColor[0].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stFillColor[1].u32color = GUI_COLOR_L_YELLOW & 0x3fffffff;
    stFillColor[2].u32color = GUI_COLOR_RED    & 0x3fffffff;

#if 0
    char pDrawBoard[BH][BW] = {

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},
        {0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},
        {0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0},
        {0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0},
        {0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 0, 3, 0, 0, 0},
        {0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    };
#eif 0
    char pDrawBoard[BH][BW] = {

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},

        {0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},
        {0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 2, 0},

        {0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},


        {0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0, 0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0},
        {0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0, 0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0},

        {0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0, 0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0},
        {0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0, 0, 0, 1, 2, 2, 2, 2, 3, 2, 2, 3, 2, 3, 0, 0, 0},

        {0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0},
        {0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0},

        {0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 3, 3, 2, 2, 2, 3, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    };

#else

    char pDrawBoard[BH][BW] = {

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},


        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},

        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0},

    };

#endif

    upleft_y = 0;
    for (i = 0; i < h; i++)
    {
        upleft_x = 0;
        for (j = 0; j < w; j++)
        {
            up      = 0;
            down    = 0;
            left    = 0;
            right   = 0;
            if(pDrawBoard[i][j] == 0)
            {
                upleft_x += xbias;
                continue;
            }

            center  = pDrawBoard[i][j];
            if (i > 0)
                up      = pDrawBoard[i-1][j];
            if (i < h - 1)
                down    = pDrawBoard[i+1][j];
            if (j > 0)
                left    = pDrawBoard[i][j-1];
            if (j < w - 1)
                right   = pDrawBoard[i][j+1];

            MPP_GUI_FILL_RECT_S(pstGuiImage, (MPP_GUI_POINT_S){upleft_x, upleft_y}, (MPP_GUI_POINT_S){upleft_x+xbias, upleft_y+ybias}, stFillColor[center-1]);
            upleft_x += xbias;
        }
        upleft_y += ybias;
    }



    upleft_y = 0;
    for (i = 0; i < h; i++)
    {
        upleft_x = 0;
        for (j = 0; j < w; j++)
        {
            if(pDrawBoard[i][j] == 0)
            {
                upleft_x += xbias;
                continue;
            }

            up      = 0;
            down    = 0;
            left    = 0;
            right   = 0;

            center  = pDrawBoard[i][j];
            if (i > 0)
                up      = pDrawBoard[i-1][j];
            if (i < h - 1)
                down    = pDrawBoard[i+1][j];
            if (j > 0)
                left    = pDrawBoard[i][j-1];
            if (j < w - 1)
                right   = pDrawBoard[i][j+1];


            if (center != up)
            {
                point1.x = upleft_x;
                point1.y = upleft_y;
                point2.x = upleft_x + xbias;
                point2.y = upleft_y + yeps;

                MPP_GUI_FILL_RECT_S(pstGuiImage, point1, point2, stLineColor[center-1]);

                stGuiRect.x1 = point1.x;
                stGuiRect.y1 = point1.y;
                stGuiRect.x2 = point2.x;
                stGuiRect.y2 = point2.y;

                stGuiRect.color = stLineColor[center-1].u32color;
                u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_FILL_RECT);
                s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
                if (SV_SUCCESS != s32Ret)
                {
                    print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
                }
            }

            if (center != down)
            {
                point1.x = upleft_x;
                point1.y = upleft_y + ybias - yeps;
                point2.x = upleft_x + xbias;
                point2.y = upleft_y + ybias;

                MPP_GUI_FILL_RECT_S(pstGuiImage, point1, point2, stLineColor[center-1]);

                stGuiRect.x1 = point1.x;
                stGuiRect.y1 = point1.y;
                stGuiRect.x2 = point2.x;
                stGuiRect.y2 = point2.y;

                stGuiRect.color = stLineColor[center-1].u32color;
                u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_FILL_RECT);
                s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
                if (SV_SUCCESS != s32Ret)
                {
                    print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
                }
            }

            if (center != left)
            {
                point1.x = upleft_x;
                point1.y = upleft_y;
                point2.x = upleft_x + xeps;
                point2.y = upleft_y + ybias;

                MPP_GUI_FILL_RECT_S(pstGuiImage, point1, point2, stLineColor[center-1]);

                stGuiRect.x1 = point1.x;
                stGuiRect.y1 = point1.y;
                stGuiRect.x2 = point2.x;
                stGuiRect.y2 = point2.y;

                stGuiRect.color = stLineColor[center-1].u32color;
                u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_FILL_RECT);
                s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
                if (SV_SUCCESS != s32Ret)
                {
                    print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
                }
            }

            if (center != right)
            {
                point1.x = upleft_x + xbias - xeps;
                point1.y = upleft_y;
                point2.x = upleft_x + xbias;
                point2.y = upleft_y + ybias;

                MPP_GUI_FILL_RECT_S(pstGuiImage, point1, point2, stLineColor[center-1]);

                stGuiRect.x1 = point1.x;
                stGuiRect.y1 = point1.y;
                stGuiRect.x2 = point2.x;
                stGuiRect.y2 = point2.y;

                stGuiRect.color = stLineColor[center-1].u32color;
                u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_FILL_RECT);
                s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
                if (SV_SUCCESS != s32Ret)
                {
                    print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
                }
            }
            upleft_x += xbias;
        }
        upleft_y += ybias;
    }



    return SV_SUCCESS;
}

#endif

/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案 --- 绘制任意形状ROI区域
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_drawBoard(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    sint32 s32Ret, i, j, k;
    sint32 s32ColorNum = 10;
    SV_POINT2_S *pstBoardPoint[3];
    MPP_GUI_COLOR stLineColor[3], stFillColor[3];
    MEDIA_GUI_NULL_S stGuiNull;
    MEDIA_GUI_LINE_S stGuiLine;
    uint16 u16mask;
    SV_BOOL bRoiEnable[3];
    float fColorScale[3];
    float ftmp;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;

    const sint32 s32MaxNum = sizeof(pstAlgExtern->stPdParam.stPdRoiBoard.fGreenPoint) / sizeof(pstAlgExtern->stPdParam.stPdRoiBoard.fGreenPoint[0]);
    PD_ROI_BOARD_S *pPdRoiBoard = &pstAlgExtern->stPdParam.stPdRoiBoard;
    MPP_GUI_POINT_S stPoint[s32MaxNum];
    sint32 s32ExpandNum = 0;
    MPP_GUI_POINT_S *pExpand = (MPP_GUI_POINT_S *) malloc(sizeof(MPP_GUI_POINT_S) * 200);

    stLineColor[0].u32color = GUI_COLOR_GREEN;
    stLineColor[1].u32color = GUI_COLOR_YELLOW;
    stLineColor[2].u32color = GUI_COLOR_RED;

    stFillColor[0].u32color = GUI_COLOR_GREEN & 0x3fffffff;
    stFillColor[1].u32color = GUI_COLOR_YELLOW & 0x3fffffff;
    stFillColor[2].u32color = GUI_COLOR_RED & 0x3fffffff;

    if(BOARD_IsCustomer(BOARD_C_ADA32V2_VT) || BOARD_IsCustomer(BOARD_C_ADA32V2_VT_A))
    {
        stLineColor[0].u32color = GUI_COLOR_PURPLE;
        stLineColor[1].u32color = GUI_COLOR_ORANGE;
        stLineColor[2].u32color = GUI_COLOR_RED;

        stFillColor[0].u32color = GUI_COLOR_PURPLE & 0x3fffffff;
        stFillColor[1].u32color = GUI_COLOR_ORANGE & 0x3fffffff;
        stFillColor[2].u32color = GUI_COLOR_RED & 0x3fffffff;

    }


    fColorScale[0] = pPdRoiBoard->fGreenScale;
    fColorScale[1] = pPdRoiBoard->fYellowScale;
    fColorScale[2] = pPdRoiBoard->fRedScale;
    pstBoardPoint[0] = pPdRoiBoard->fGreenPoint;
    pstBoardPoint[1] = pPdRoiBoard->fYellowPoint;
    pstBoardPoint[2] = pPdRoiBoard->fRedPoint;

    bRoiEnable[0] = pstAlgExtern->stPdParam.bPdRoiGreen;
    bRoiEnable[1] = pstAlgExtern->stPdParam.bPdRoiYellow;
    bRoiEnable[2] = pstAlgExtern->stPdParam.bPdRoiRed;

    u16mask = MEDIA_GUI_GET_MASK(s32Chn, MEDIA_GUI_PLANE_PRIME, MEDIA_GUI_OP_CLEAR);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiNull);
    if (s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MEDIA_GUI_INSERT failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

    for(i = 0; i < 3; i++)
    {
        for(j = 0; j < 10; j++)
        {
            ftmp = pstBoardPoint[i][j].dX;
            pstBoardPoint[i][j].dX = min(0.99, max(0.01, ftmp));
            ftmp = pstBoardPoint[i][j].dY;
            pstBoardPoint[i][j].dY = min(0.99, max(0.01, ftmp));
        }
    }

    for (i = 0; i < 3; i++)
    {

        if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
            continue;

        if(bRoiEnable[i] == SV_FALSE)
            continue;

        for (j = 0; j < s32ColorNum; j++)
        {
            stPoint[j].x = pstBoardPoint[i][j].dX;
            stPoint[j].y = pstBoardPoint[i][j].dY;
            //print_level(SV_INFO, "stPoint[i%d][j%d]:%f,%f\n", i, j, stPoint[j].x, stPoint[j].y);
        }

        s32Ret = MPP_GUI_3BEZIER_CURVE_FIT_GET_S(stPoint, s32ColorNum, fColorScale[i], pExpand, &s32ExpandNum);
        if (s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_3BEZIER_CURVE_FIT_GET_S failed! [err=#%x]!\n", s32Ret);
            free(pExpand);
            continue;
        }

        //print_level(SV_INFO, "s32ExpandNum:%d\n", s32ExpandNum);

        for (j = 0; j < s32ExpandNum; j++)
        {

            stGuiLine.x1 = pExpand[j].x;
            stGuiLine.y1 = pExpand[j].y;
            stGuiLine.x2 = pExpand[(j+1) % s32ExpandNum ].x;
            stGuiLine.y2 = pExpand[(j+1) % s32ExpandNum ].y;
            stGuiLine.stick = 3;
            stGuiLine.color = stLineColor[i].u32color;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, MEDIA_GUI_PLANE_PRIME, MEDIA_GUI_OP_DRAW_LINE);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
            if (s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT failed! (i%d, j%d) [err=%#x]\n", i, j,  s32Ret);
                continue;
            }
        }


        if(m_stVoInfo.bOsdEnable != SV_TRUE)
            continue;

        for (k = 0; k < s32ExpandNum; k++)
        {
            pExpand[k] = ROT(pExpand[k]);
        }
#if 1

        if (pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL)
        {
            //s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S_2(pstGuiImage, pExpand, s32ExpandNum, stFillColor[i]);
            s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S_2(pstGuiImage, pExpand, s32ExpandNum, stFillColor[i]);
            if (s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "i=%d MPP_GUI_FILL_CLOSE_MUTIL_LINE_S failed! [err=%#x]\n", i, s32Ret);
                continue;
            }
        }
#endif


        s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, pExpand, s32ExpandNum, stLineColor[i], 3);
        if (s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "i=%d MPP_GUI_FILL_CLOSE_MUTIL_LINE_S failed! [err=%#x]\n", i, s32Ret);
            continue;
        }


    }

    free(pExpand);

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 绘制通用图标检测算法相关固定图案 --- 绘制矩形框
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD_GeneralIcon(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    int i, j, k;
    sint32 s32Ret;
    uint16 u16mask;
    float dx = 0.005;
    MPP_GUI_POINT_S stPoints[8];
    MPP_GUI_COLOR stColor;
    MEDIA_GUI_LINE_S stGuiLine;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;

    stColor.u32color = GUI_COLOR_YELLOW    & 0x3fffffff;

    if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_HIDE)
        return SV_SUCCESS;

    /* 右上角画矩形框 */
    stPoints[0].x = 0.75;
    stPoints[0].y = 0.35;
    stPoints[1].x = 0.99;
    stPoints[1].y = 0.35;
    stPoints[2].x = 0.99;
    stPoints[2].y = 0.01;
    stPoints[3].x = 0.75;
    stPoints[3].y = 0.01;


    for(j = 0; j < 4; j++)
    {
        stGuiLine.x1 = stPoints[j].x;
        stGuiLine.y1 = stPoints[j].y;
        stGuiLine.x2 = stPoints[(j+1)%4].x;
        stGuiLine.y2 = stPoints[(j+1)%4].y;
        stGuiLine.color = stColor.u32color;
        stGuiLine.stick = 4;

        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT failed. [err=%#x]\n", s32Ret);
        }
    }

    if(m_stVoInfo.bOsdEnable != SV_TRUE)
    {
        return SV_SUCCESS;
    }

    for(k = 0; k < 4; k++)
    {
        stPoints[k] = ROT(stPoints[k]);
    }
    s32Ret = MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stColor, 4 * 2);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MPP_GUI_PAINT_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
    }

    if(pstAlgExtern->stPdParam.enRoiGui == CFG_PDROI_GUI_FILL){

        s32Ret = MPP_GUI_FILL_CLOSE_MUTIL_LINE_S(pstGuiImage, stPoints, 4, stColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
    }

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 绘制半透明边框算法相关固定图案 --- 绘制矩形框
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 有static变量
 *****************************************************************************/
sint32 mpp_vo_paint_PD_RectEdge(MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    sint32 i, j;
    sint32 s32Ret;
    uint16 u16mask;
    MPP_GUI_POINT_S stPoints[8];
    MPP_GUI_COLOR stColor, tmpColor;
    MEDIA_GUI_RECT_S stGuiRect;
    uint32 vosdColor;
    static sint32 bTrigger = 0;
    static struct timespec tvStart = {0, 0};
    static struct timespec tvNow = {0, 0};
    sint32 n = 4;        /* 边框厚度 */
    sint32 s32Interval = 300;      //间隔时间

    s32Ret = mpp_vosd_GetRectColor(&vosdColor);
    if (s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vosd_GetRectColor fail! [err=%d]\n", s32Ret);
        return SV_FALSE;
    }

    if (vosdColor != GUI_COLOR_RED && vosdColor != GUI_COLOR_PURPLE && vosdColor!= GUI_COLOR_ORANGE)
    {
        return 1;           /* 没有检测到行人，返回1 */
    }

    if(!bTrigger)
    {
        clock_gettime(CLOCK_MONOTONIC, &tvStart);
        stColor.u32color = vosdColor & 0x5fffffff;
        bTrigger = 1;
    }
    else
    {
        clock_gettime(CLOCK_MONOTONIC, &tvNow);
        if ((1000*tvNow.tv_sec + tvNow.tv_nsec/1000000) - (1000*tvStart.tv_sec + tvStart.tv_nsec/1000000) \
          > s32Interval)
        {
            stColor.u32color = vosdColor & 0x9fffffff;      /* 定时变换透明度 */
            bTrigger = 0;   /* 重置时间 */
        }
    }

    /* 右边画矩形框 */
    stPoints[0].x = 0.99;
    stPoints[0].y = 0.00;
    stPoints[1].x = 1;
    stPoints[1].y = 1;
    tmpColor = stColor;

    for (i = 0; i < n+1; i++)
    {
        stGuiRect.x1 = stPoints[0].x;
        stGuiRect.y1 = stPoints[0].y;
        stGuiRect.x2 = stPoints[1].x;
        stGuiRect.y2 = stPoints[1].y;
        stGuiRect.color = tmpColor.u32color;
        stGuiRect.stick = 0;

        s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], tmpColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
        stPoints[0].x = stPoints[0].x - 0.01;
        stPoints[0].y = 0.00;
        stPoints[1].x = stPoints[1].x - 0.01;
        stPoints[1].y = 1;
        tmpColor.u32color = tmpColor.u32color - 0x15000000;       /*增加透明度*/
    }

    /* 左边画矩形框 */
    stPoints[4].x = 0.00;
    stPoints[4].y = 0.00;
    stPoints[5].x = 0.01;
    stPoints[5].y = 1;
    tmpColor = stColor;
    for (i = 0; i < n+1; i++)
    {
        stGuiRect.x1 = stPoints[4].x;
        stGuiRect.y1 = stPoints[4].y;
        stGuiRect.x2 = stPoints[5].x;
        stGuiRect.y2 = stPoints[5].y;
        stGuiRect.color = tmpColor.u32color;
        stGuiRect.stick = 0;

        s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[4], stPoints[5], tmpColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
        stPoints[4].x = stPoints[4].x + 0.01;
        stPoints[4].y = 0.00;
        stPoints[5].x = stPoints[5].x + 0.01;
        stPoints[5].y = 1;
        tmpColor.u32color = tmpColor.u32color - 0x15000000;       /*增加透明度*/
    }

    /* 上边画矩形框 */
    stPoints[2].x = 0.00;
    stPoints[2].y = 0.00;
    stPoints[3].x = 1;
    stPoints[3].y = 0.02;
    tmpColor = stColor;
    for (i = 0; i < n; i++)
    {
        stGuiRect.x1 = stPoints[2].x;
        stGuiRect.y1 = stPoints[2].y;
        stGuiRect.x2 = stPoints[3].x;
        stGuiRect.y2 = stPoints[3].y;
        stGuiRect.color = tmpColor.u32color;
        stGuiRect.stick = 0;

        s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[2], stPoints[3], tmpColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
        stPoints[2].x = 0.00;
        stPoints[2].y = stPoints[2].y + 0.02;
        stPoints[3].x = 1;
        stPoints[3].y = stPoints[3].y + 0.02;
        tmpColor.u32color = tmpColor.u32color - 0x15000000;       /*增加透明度*/
    }

    /* 下边画矩形框 */
    stPoints[6].x = 0.00;
    stPoints[6].y = 0.98;
    stPoints[7].x = 1;
    stPoints[7].y = 1;
    tmpColor = stColor;
    for (i = 0; i < n; i++)
    {
        stGuiRect.x1 = stPoints[6].x;
        stGuiRect.y1 = stPoints[6].y;
        stGuiRect.x2 = stPoints[7].x;
        stGuiRect.y2 = stPoints[7].y;
        stGuiRect.color = tmpColor.u32color;
        stGuiRect.stick = 0;

        s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[6], stPoints[7], tmpColor);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MPP_GUI_FILL_CLOSE_MUTIL_LINE_S fail! [err=%d]\n", s32Ret);
        }
        stPoints[6].x = 0.00;
        stPoints[6].y = stPoints[6].y - 0.02;
        stPoints[7].x = 1;
        stPoints[7].y = stPoints[7].y - 0.02;
        tmpColor.u32color = tmpColor.u32color - 0x15000000;       /*增加透明度*/
    }

    return s32Ret;
}


/******************************************************************************
 * 函数功能: 绘制行人检测(PD)算法相关固定图案
 * 输入参数: pstAlgExtern --- 算法扩展信息
             pstGuiImage  --- 前景图像信息
             pstGuiDraw   --- 提交给OSD的绘图数据
             s32Chn       --- 通道
             stPlitMode   --- 显示模式
 * 输出参数: 无
 * 返回值  : 无
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vo_paint_PD(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn, SPLIT_MODE stPlitMode)
{
    sint32 s32Ret;
    uint16 u16mask;
    MEDIA_GUI_NULL_S stGuiNull;
    MEDIA_GUI_BITMAP_S stBitMap;
    SV_ROT_ANGLE_E enAngle = m_stVoInfo.enRotateAngle;

    if(pstAlgExtern == NULL || pstGuiImage == NULL || pstGuiDraw == NULL)
        return ERR_NULL_PTR;

    u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_CLEAR);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiNull);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
    }

    if(!pstAlgExtern->bAlgEnable)
        return SV_SUCCESS;

    switch(pstAlgExtern->stPdParam.enRoiStyle)
    //switch(CFG_PDROI_DRAWBOARD)
    {
        case CFG_PDROI_BOTTOM:
            s32Ret = mpp_vo_paint_PD_bottom(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_bottom[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            break;
        case CFG_PDROI_LEFT:
        case CFG_PDROI_RIGHT:
            s32Ret = mpp_vo_paint_PD_left_right(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_bottom[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            break;
        case CFG_PDROI_SEMICIRCLE:
            s32Ret = mpp_vo_paint_PD_semiccircle(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_bottom[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            break;
        case CFG_PDROI_ELLIPSE:
            s32Ret = mpp_vo_paint_PD_ellipse(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_bottom[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            break;
        case CFG_PDROI_DRAWBOARD:
            s32Ret = mpp_vo_paint_PD_drawBoard(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_bottom[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
            break;
        default:
            print_level(SV_ERROR, "cannot analyse enRoiStyle[%d]:%d failed! [err=%x]\n", s32Chn, pstAlgExtern->stPdParam.enRoiStyle, s32Ret);
            return SV_FAILURE;
            break;
    }

    if (pstAlgExtern->stPdParam.enRoiStyle != CFG_PDROI_DRAWBOARD)
    {
        if(pstAlgExtern->stPdParam.enPdHollow)
        {
            s32Ret = mpp_vo_paint_PD_hollow(pstAlgExtern, pstGuiImage, pstGuiDraw, s32Chn, stPlitMode);
            if (SV_SUCCESS != s32Ret)
            {
                print_level(SV_ERROR, "mpp_vo_Paint_PD_hollow[%d] failed! [err=%x]\n", s32Chn, s32Ret);
                return s32Ret;
            }
        }
    }

    return SV_SUCCESS;
}


sint32 mpp_vo_paint_APC(VALG_EXTERN_S *pstAlgExtern, MPP_GUI_IMAGE_S *pstGuiImage, MEDIA_GUI_DRAW_S *pstGuiDraw, sint32 s32Chn)
{
    sint32 s32Ret, s32Index, i;
    uint16 u16mask;
    MPP_GUI_COLOR stTmpColor;
    MEDIA_GUI_RECT_S stGuiRect;
    MEDIA_GUI_LINE_S stGuiLine;
    MEDIA_GUI_LINE_S stGuiNull;
    MPP_GUI_POINT_S stPoints[8];
    MPP_GUI_FORMAT enFormat;

    sint32 s32InColor = GUI_COLOR_APC_YELLOW & 0x3fffffff;
    sint32 s32OutColor = GUI_COLOR_APC_GREEN & 0x3fffffff;

    if(!pstAlgExtern->bAlgEnable)
        return SV_SUCCESS;

    /* 箭头坐标 */
    float szArrowPointS[4][14] =
    {
        {0.0224,0.5333, 0.040630,0.4843, 0.03229,0.4843, 0.03229,0.4343, 0.01302,0.4343, 0.01302,0.4843, 0.003125,0.4843},
        {0.0224,0.4667, 0.003646,0.5130, 0.01250,0.5130, 0.01250,0.5657, 0.03177,0.5657, 0.03177,0.5130, 0.041150,0.5130},
        {0.5026,0.03704, 0.4776,0.01111, 0.4776,0.02315, 0.4516,0.02315, 0.4516,0.04907, 0.4766,0.04907, 0.4766,0.06389},
        {0.4958,0.03704, 0.5219,0.01204, 0.5219,0.02407, 0.5490,0.02407, 0.5490,0.05093, 0.5219,0.05093, 0.5219,0.06296}
    };

    enFormat = pstGuiImage->format;

    if(pstAlgExtern == NULL || pstGuiImage == NULL || pstGuiDraw == NULL)
        return ERR_NULL_PTR;

    u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_CLEAR);
    s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiNull);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
    }

    switch (pstAlgExtern->stApcParam.enApcDirection)
    {
        case CFG_APC_DIRECTION_DOWM:
            stGuiRect.color = s32OutColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.stApcDivider.dY;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32OutColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stGuiRect.color = s32InColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.stApcDivider.dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32InColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }
            break;

        case CFG_APC_DIRECTION_UP:
            stGuiRect.color = s32InColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.stApcDivider.dY;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32InColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stGuiRect.color = s32OutColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.stApcDivider.dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32OutColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }
            break;


        case CFG_APC_DIRECTION_RIGHT:
            stGuiRect.color = s32InColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.stApcDivider.dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32InColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stGuiRect.color = s32OutColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.stApcDivider.dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32OutColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }
            break;

        case CFG_APC_DIRECTION_LEFT:
            stGuiRect.color = s32OutColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.stApcDivider.dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;

            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32OutColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stGuiRect.color = s32InColor;
            stGuiRect.stick = 4;
            stGuiRect.x1 = pstAlgExtern->stApcParam.stApcDivider.dX;
            stGuiRect.y1 = pstAlgExtern->stApcParam.astApcDetectionPoints[0].dY;
            stGuiRect.x2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dX;
            stGuiRect.y2 = pstAlgExtern->stApcParam.astApcDetectionPoints[1].dY;
            u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_RECT);
            s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiRect);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }

            stPoints[0].x = stGuiRect.x1;
            stPoints[0].y = stGuiRect.y1;
            stPoints[1].x = stGuiRect.x2;
            stPoints[1].y = stGuiRect.y2;
            s32Ret = MPP_GUI_FILL_RECT_S(pstGuiImage, stPoints[0], stPoints[1], MPP_GUI_GetColor(enFormat, s32InColor));
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
            }
            break;
    }

    if(m_stVoInfo.bOsdEnable != SV_TRUE)
    {
        memset(pstGuiImage->pbmp, 0x00, MPP_GUI_GetSize(pstGuiImage));
    }

#if 0
    /* 绘制方向箭头 */
    for(i = 0; i < 7; i++)
    {
        stGuiLine.stick = 4;
        stGuiLine.color = GUI_COLOR_GREEN;
        stGuiLine.x1 = szArrowPointS[s32Index][2*i];
        stGuiLine.y1 = szArrowPointS[s32Index][2*i+1];
        stGuiLine.x2 = szArrowPointS[s32Index][(2*i+2)%14];
        stGuiLine.y2 = szArrowPointS[s32Index][(2*i+3)%14];
        u16mask = MEDIA_GUI_GET_MASK(s32Chn, 1, MEDIA_GUI_OP_DRAW_LINE);
        s32Ret = MEDIA_GUI_INSERT(*pstGuiDraw, u16mask, stGuiLine);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "MEDIA_GUI_INSERT[%d] failed! [err=%x]\n", s32Chn, s32Ret);
        }
    }
#endif
    return SV_SUCCESS;
}

sint32 mpp_vo_CvbsStop()
{
#if (BOARD == BOARD_ADA32IR)
    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;
    m_stVoInfo.bIrCvbs = SV_FALSE;
#endif
    return SV_SUCCESS;
}

sint32 mpp_vo_CvbsStart()
{
#if (BOARD == BOARD_ADA32IR)
    m_stVoInfo.szVoPrimaryGui.bUpdate = SV_TRUE;
    m_stVoInfo.bIrCvbs = SV_TRUE;
#endif
    return SV_SUCCESS;
}



