#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "app_runtime_icon.h"
#include "../positron_image/positron_image.h"

static unsigned int icon_u16(const unsigned char *p)
{ return (unsigned int)p[0] | ((unsigned int)p[1]<<8); }
static unsigned long icon_u32(const unsigned char *p)
{ return (unsigned long)p[0] | ((unsigned long)p[1]<<8) | ((unsigned long)p[2]<<16) | ((unsigned long)p[3]<<24); }
static int icon_png(const unsigned char *data,unsigned int len)
{ return len>=8 && !memcmp(data,"\211PNG\r\n\032\n",8); }

/* Decode ICO's uncompressed bottom-up XOR and AND planes. No native ICO
 * loader dependency: CreateIconIndirect is available on CE5 as well. */
static int icon_dib(const unsigned char *data,unsigned int len,unsigned char *pixels,int size)
{
    unsigned long header,colors,stride,mask_stride,offset,required;
    unsigned int width,height,bits,x,y,sx,sy,index,mask,alpha;
    const unsigned char *row,*palette,*p,*and_row;
    unsigned char *out;
    int has_alpha;
    if(len<40) return 1;
    header=icon_u32(data); width=(unsigned int)icon_u32(data+4);
    height=(unsigned int)icon_u32(data+8);
    bits=icon_u16(data+14);
    if(header<40 || header>len || !width || width>256 || !height || height>512 ||
            (height&1) || icon_u16(data+12)!=1 || icon_u32(data+16)!=BI_RGB ||
            (bits!=32 && bits!=24 && bits!=8 && bits!=4 && bits!=1)) return 1;
    height/=2; colors=bits<=8 ? icon_u32(data+32) : 0;
    if(bits<=8 && !colors) colors=1UL<<bits;
    if(colors>256 || (bits<=8 && colors>(1UL<<bits))) return 1;
    offset=header+colors*4; stride=((width*bits+31)/32)*4;
    mask_stride=((width+31)/32)*4; required=offset+(stride+mask_stride)*height;
    if(required>len) return 1;
    palette=data+header; has_alpha=0;
    if(bits==32) for(y=0;y<height;++y) for(x=0;x<width;++x)
        if(data[offset+y*stride+x*4+3]) has_alpha=1;
    for(y=0;y<(unsigned int)size;++y) {
        sy=y*height/(unsigned int)size;
        row=data+offset+(height-1-sy)*stride;
        and_row=data+offset+stride*height+(height-1-sy)*mask_stride;
        for(x=0;x<(unsigned int)size;++x) {
            sx=x*width/(unsigned int)size; out=pixels+(y*size+x)*4;
            mask=(and_row[sx/8]>>(7-(sx%8)))&1;
            alpha=255;
            if(bits>=24) {
                p=row+sx*(bits/8);
                if(bits==32 && has_alpha) alpha=p[3];
            } else {
                if(bits==8) index=row[sx];
                else if(bits==4) index=(row[sx/2]>>((sx&1) ? 0 : 4))&15;
                else index=(row[sx/8]>>(7-(sx%8)))&1;
                if(index>=colors) return 1;
                p=palette+index*4;
            }
            if(mask) alpha=0;
            out[0]=(unsigned char)(p[0]*alpha/255);
            out[1]=(unsigned char)(p[1]*alpha/255);
            out[2]=(unsigned char)(p[2]*alpha/255); out[3]=(unsigned char)alpha;
        }
    }
    return 0;
}

static HBITMAP icon_surface(HDC dc,int size,void **pixels)
{
    BITMAPINFO info;
    memset(&info,0,sizeof(info)); info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=size; info.bmiHeader.biHeight=-size;
    info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32;
    info.bmiHeader.biCompression=BI_RGB;
    return CreateDIBSection(dc,&info,DIB_RGB_COLORS,pixels,NULL,0);
}

/* Image DLL is not directly linked by the EXE. All retained image calls and
 * DLL release stay on this thread. Two backgrounds recover decoded alpha. */
static int icon_image(const unsigned char *data,unsigned int len,unsigned char *pixels,int size)
{
    int (*create)(const char *,int,PIMAGE_BITMAP *);
    int (*draw)(PIMAGE_BITMAP,HDC,int,int,int,int);
    void (*release)(PIMAGE_BITMAP);
    HMODULE module;
    PIMAGE_BITMAP image;
    WCHAR path[MAX_PATH],*slash;
    HDC dc;
    HBITMAP bitmap,old;
    unsigned char *surface,*white;
    unsigned int i,n,alpha;
    DWORD count;
    int rc;
    module=NULL; image=NULL; dc=NULL; bitmap=NULL; old=NULL; white=NULL; rc=1;
    count=GetModuleFileNameW(NULL,path,MAX_PATH);
    if(!count || count>=MAX_PATH) return 1;
    slash=wcsrchr(path,L'\\'); if(!slash || slash-path+20>=MAX_PATH) return 1;
    wcscpy(slash+1,L"positron_image.dll");
    module=LoadLibraryW(path);
#ifdef _WIN32_WCE
    if(!module) module=LoadLibraryW(L"\\Windows\\positron_image.dll");
#endif
    if(!module) return 1;
    create=(int (*)(const char *,int,PIMAGE_BITMAP *))GetProcAddress(module,TEXT("PImage_CreateBitmapFromMemory"));
    draw=(int (*)(PIMAGE_BITMAP,HDC,int,int,int,int))GetProcAddress(module,TEXT("PImage_DrawBitmap"));
    release=(void (*)(PIMAGE_BITMAP))GetProcAddress(module,TEXT("PImage_FreeBitmap"));
    if(!create || !draw || !release || create((const char *)data,(int)len,&image)!=PIMAGE_OK) goto done;
    dc=CreateCompatibleDC(NULL); if(!dc) goto done;
    bitmap=icon_surface(dc,size,(void **)&surface); if(!bitmap) goto done;
    old=(HBITMAP)SelectObject(dc,bitmap); n=(unsigned int)size*size*4;
    white=(unsigned char *)malloc(n); if(!white) goto done;
    memset(surface,255,n);
    if(draw(image,dc,0,0,size,size)!=PIMAGE_OK) goto done;
#ifndef _WIN32_WCE
    GdiFlush();
#endif
    memcpy(white,surface,n); memset(surface,0,n);
    if(draw(image,dc,0,0,size,size)!=PIMAGE_OK) goto done;
#ifndef _WIN32_WCE
    GdiFlush();
#endif
    for(i=0;i<n;i+=4) {
        alpha=255U-(unsigned int)(white[i]>=surface[i] ? white[i]-surface[i] : 0);
        pixels[i]=surface[i]; pixels[i+1]=surface[i+1]; pixels[i+2]=surface[i+2];
        pixels[i+3]=(unsigned char)alpha;
    }
    rc=0;
done:
    free(white);
    if(old) SelectObject(dc,old);
    if(bitmap) DeleteObject(bitmap);
    if(dc) DeleteDC(dc);
    if(image && release) release(image);
    FreeLibrary(module); return rc;
}

static HICON icon_create(const unsigned char *data,unsigned int len,int ico,int size)
{
    unsigned int count,i,best,score,best_score,w,h,offset,bytes,mask_stride,x,y;
    const unsigned char *entry;
    HDC dc;
    HBITMAP color,mask;
    HICON icon;
    ICONINFO info;
    unsigned char *pixels,*mask_bits;
    int rc;
    if(size<1 || size>256) return NULL;
    if(ico) {
        if(len<6 || icon_u16(data)!=0 || icon_u16(data+2)!=1) return NULL;
        count=icon_u16(data+4); if(!count || count>(len-6)/16) return NULL;
        best=0; best_score=0xffffffffU;
        for(i=0;i<count;++i) {
            entry=data+6+i*16; w=entry[0] ? entry[0] : 256; h=entry[1] ? entry[1] : 256;
            offset=(unsigned int)icon_u32(entry+12); bytes=(unsigned int)icon_u32(entry+8);
            if(!bytes || offset<6+count*16 || offset>len || bytes>len-offset) continue;
            score=(unsigned int)abs((int)w-size)+(unsigned int)abs((int)h-size);
            score=score*64+(32-(icon_u16(entry+6)>32 ? 32 : icon_u16(entry+6)));
            if(score<best_score) { best=i; best_score=score; }
        }
        if(best_score==0xffffffffU) return NULL;
        entry=data+6+best*16; offset=(unsigned int)icon_u32(entry+12);
        len=(unsigned int)icon_u32(entry+8); data+=offset;
    }
    dc=CreateCompatibleDC(NULL); if(!dc) return NULL;
    color=icon_surface(dc,size,(void **)&pixels); mask=NULL; icon=NULL; mask_bits=NULL;
    if(!color) goto done;
    rc=ico && !icon_png(data,len) ? icon_dib(data,len,pixels,size) : icon_image(data,len,pixels,size);
    if(rc) goto done;
    mask_stride=((size+15)/16)*2;
    mask_bits=(unsigned char *)calloc(mask_stride*size,1); if(!mask_bits) goto done;
    for(y=0;y<(unsigned int)size;++y) for(x=0;x<(unsigned int)size;++x)
        if(!pixels[(y*size+x)*4+3]) mask_bits[y*mask_stride+x/8]|=(unsigned char)(0x80>>(x%8));
    mask=CreateBitmap(size,size,1,1,mask_bits); if(!mask) goto done;
    memset(&info,0,sizeof(info)); info.fIcon=TRUE; info.hbmColor=color; info.hbmMask=mask;
    icon=CreateIconIndirect(&info);
done:
    free(mask_bits); if(mask) DeleteObject(mask); if(color) DeleteObject(color); DeleteDC(dc);
    return icon;
}

int AppRuntimeIcon_CreateFromMemory(const unsigned char *data,unsigned int len,const char *path,
        HICON *small_icon,HICON *big_icon)
{
    const char *extension;
    int ico;
    HICON a,b;
    if(!small_icon || !big_icon || small_icon==big_icon) return 1;
    *small_icon=NULL; *big_icon=NULL;
    if(!data || !len || len>65536 || !path) return 1;
    extension=strrchr(path,'.'); if(!extension) return 1;
    ico=!_stricmp(extension,".ico");
    if(!ico && _stricmp(extension,".png") && _stricmp(extension,".bmp")) return 1;
    a=icon_create(data,len,ico,GetSystemMetrics(SM_CXSMICON));
    b=icon_create(data,len,ico,GetSystemMetrics(SM_CXICON));
    if(!a || !b) { if(a) DestroyIcon(a); if(b) DestroyIcon(b); return 1; }
    *small_icon=a; *big_icon=b; return 0;
}

void AppRuntimeIcon_Destroy(HICON *small_icon,HICON *big_icon)
{
    HICON a,b;
    a=small_icon ? *small_icon : NULL; b=big_icon ? *big_icon : NULL;
    if(small_icon) *small_icon=NULL; if(big_icon) *big_icon=NULL;
    if(a) DestroyIcon(a); if(b && b!=a) DestroyIcon(b);
}
