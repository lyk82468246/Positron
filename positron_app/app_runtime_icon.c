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
static void icon_put16(unsigned char *p,unsigned int v)
{ p[0]=(unsigned char)(v&0xffU); p[1]=(unsigned char)((v>>8)&0xffU); }
static void icon_put32(unsigned char *p,unsigned long v)
{
    p[0]=(unsigned char)(v&0xffUL); p[1]=(unsigned char)((v>>8)&0xffUL);
    p[2]=(unsigned char)((v>>16)&0xffUL); p[3]=(unsigned char)((v>>24)&0xffUL);
}
static int icon_png(const unsigned char *data,unsigned int len)
{ return len>=8 && !memcmp(data,"\211PNG\r\n\032\n",8); }

/* Decode ICO's uncompressed bottom-up XOR and AND planes into top-down
 * straight BGRA pixels (B, G, R, A). Transparent pixels are zeroed. */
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
            if(mask && !(bits==32 && has_alpha)) alpha=0;
            if(!alpha) {
                out[0]=0; out[1]=0; out[2]=0; out[3]=0;
            } else {
                out[0]=p[0]; out[1]=p[1]; out[2]=p[2]; out[3]=(unsigned char)alpha;
            }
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
 * DLL release stay on this thread. Two backgrounds recover straight BGRA. */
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
    unsigned int i,n,alpha,c,v;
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
        if(!alpha) {
            pixels[i]=0; pixels[i+1]=0; pixels[i+2]=0; pixels[i+3]=0;
        } else {
            for(c=0;c<3;++c) {
                v=(unsigned int)surface[i+c]*255U/alpha;
                pixels[i+c]=(unsigned char)(v>255U ? 255U : v);
            }
            pixels[i+3]=(unsigned char)alpha;
        }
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

/* Select the best matching frame from an ICO directory, or pass PNG/BMP raw. */
static int icon_decode_straight(const unsigned char *data,unsigned int len,int ico,
        unsigned char *pixels,int size)
{
    unsigned int count,i,best,score,best_score,w,h,offset,bytes;
    const unsigned char *entry;
    if(size<1 || size>256) return 1;
    if(ico) {
        if(len<6 || icon_u16(data)!=0 || icon_u16(data+2)!=1) return 1;
        count=icon_u16(data+4); if(!count || count>(len-6)/16) return 1;
        best=0; best_score=0xffffffffU;
        for(i=0;i<count;++i) {
            entry=data+6+i*16; w=entry[0] ? entry[0] : 256; h=entry[1] ? entry[1] : 256;
            offset=(unsigned int)icon_u32(entry+12); bytes=(unsigned int)icon_u32(entry+8);
            if(!bytes || offset<6+count*16 || offset>len || bytes>len-offset) continue;
            score=(unsigned int)abs((int)w-size)+(unsigned int)abs((int)h-size);
            score=score*64+(32-(icon_u16(entry+6)>32 ? 32 : icon_u16(entry+6)));
            if(score<best_score) { best=i; best_score=score; }
        }
        if(best_score==0xffffffffU) return 1;
        entry=data+6+best*16; offset=(unsigned int)icon_u32(entry+12);
        len=(unsigned int)icon_u32(entry+8); data+=offset;
    }
    return ico && !icon_png(data,len) ? icon_dib(data,len,pixels,size) : icon_image(data,len,pixels,size);
}

static HICON icon_create(const unsigned char *data,unsigned int len,int ico,int size)
{
    unsigned int mask_stride,x,y,alpha;
    HDC dc;
    HBITMAP color,mask;
    HICON icon;
    ICONINFO info;
    unsigned char *pixels,*mask_bits,*p;
#ifdef _WIN32_WCE
    HDC screen_dc,ddb_dc;
    HBITMAP ddb,old_dib,old_ddb;
#endif
    if(size<1 || size>256) return NULL;
    dc=CreateCompatibleDC(NULL); if(!dc) return NULL;
    color=icon_surface(dc,size,(void **)&pixels); mask=NULL; icon=NULL; mask_bits=NULL;
#ifdef _WIN32_WCE
    screen_dc=NULL; ddb_dc=NULL; ddb=NULL; old_dib=NULL; old_ddb=NULL;
#endif
    if(!color) goto done;
    if(icon_decode_straight(data,len,ico,pixels,size)) goto done;
    mask_stride=((size+15)/16)*2;
    mask_bits=(unsigned char *)calloc(mask_stride*size,1); if(!mask_bits) goto done;
    for(y=0;y<(unsigned int)size;++y) {
        for(x=0;x<(unsigned int)size;++x) {
            p=pixels+(y*size+x)*4;
            alpha=p[3];
#ifdef _WIN32_WCE
            /* CE5/WM6 16bpp GWES icons use 1bpp AND transparency + compatible
             * DDB XOR color; zero masked pixels so (dst & 1) ^ 0 == dst. */
            if(alpha<128U) {
                mask_bits[y*mask_stride+x/8]|=(unsigned char)(0x80>>(x%8));
                p[0]=0; p[1]=0; p[2]=0; p[3]=0;
            }
#else
            if(!alpha) {
                mask_bits[y*mask_stride+x/8]|=(unsigned char)(0x80>>(x%8));
                p[0]=0; p[1]=0; p[2]=0;
            } else {
                p[0]=(unsigned char)((unsigned int)p[0]*alpha/255U);
                p[1]=(unsigned char)((unsigned int)p[1]*alpha/255U);
                p[2]=(unsigned char)((unsigned int)p[2]*alpha/255U);
            }
#endif
        }
    }
    mask=CreateBitmap(size,size,1,1,mask_bits); if(!mask) goto done;
    memset(&info,0,sizeof(info)); info.fIcon=TRUE; info.hbmMask=mask;
#ifdef _WIN32_WCE
    screen_dc=GetDC(NULL);
    if(!screen_dc) goto done;
    ddb=CreateCompatibleBitmap(screen_dc,size,size);
    ddb_dc=CreateCompatibleDC(screen_dc);
    if(!ddb || !ddb_dc) goto done;
    old_dib=(HBITMAP)SelectObject(dc,color);
    old_ddb=(HBITMAP)SelectObject(ddb_dc,ddb);
    BitBlt(ddb_dc,0,0,size,size,dc,0,0,SRCCOPY);
    SelectObject(dc,old_dib); old_dib=NULL;
    SelectObject(ddb_dc,old_ddb); old_ddb=NULL;
    info.hbmColor=ddb;
#else
    info.hbmColor=color;
#endif
    icon=CreateIconIndirect(&info);
done:
#ifdef _WIN32_WCE
    if(old_dib) SelectObject(dc,old_dib);
    if(old_ddb && ddb_dc) SelectObject(ddb_dc,old_ddb);
    if(ddb_dc) DeleteDC(ddb_dc);
    if(ddb) DeleteObject(ddb);
    if(screen_dc) ReleaseDC(NULL,screen_dc);
#endif
    free(mask_bits); if(mask) DeleteObject(mask); if(color) DeleteObject(color); DeleteDC(dc);
    return icon;
}

static int icon_parse_format(const unsigned char *data,unsigned int len,const char *path,int *out_ico)
{
    const char *extension;
    int ico;
    if(!data || !len || len>65536 || !path || !out_ico) return 1;
    extension=strrchr(path,'.'); if(!extension) return 1;
    ico=!_stricmp(extension,".ico");
    if(!ico && _stricmp(extension,".png") && _stricmp(extension,".bmp")) return 1;
    *out_ico=ico;
    return 0;
}

int AppRuntimeIcon_CreateFromMemory(const unsigned char *data,unsigned int len,const char *path,
        HICON *small_icon,HICON *big_icon)
{
    int ico;
    HICON a,b;
    if(!small_icon || !big_icon || small_icon==big_icon) return 1;
    *small_icon=NULL; *big_icon=NULL;
    if(icon_parse_format(data,len,path,&ico)) return 1;
    a=icon_create(data,len,ico,GetSystemMetrics(SM_CXSMICON));
    b=icon_create(data,len,ico,GetSystemMetrics(SM_CXICON));
    if(!a || !b) { if(a) DestroyIcon(a); if(b) DestroyIcon(b); return 1; }
    *small_icon=a; *big_icon=b; return 0;
}

/* Encode one top-down straight BGRA bitmap into an uncompressed 32bpp
 * bottom-up RT_ICON DIB (BITMAPINFOHEADER + XOR plane + 1bpp AND mask). */
static void icon_encode_dib(const unsigned char *pixels,int size,unsigned char *out)
{
    unsigned int mask_stride,xor_bytes,and_bytes,x,y;
    unsigned char *xor_dst,*and_dst;
    const unsigned char *src;
    mask_stride=((unsigned int)size+31U)/32U*4U;
    xor_bytes=(unsigned int)size*(unsigned int)size*4U;
    and_bytes=mask_stride*(unsigned int)size;
    memset(out,0,40U+xor_bytes+and_bytes);
    icon_put32(out+0,40UL);
    icon_put32(out+4,(unsigned long)size);
    icon_put32(out+8,(unsigned long)(size*2));
    icon_put16(out+12,1U);
    icon_put16(out+14,32U);
    icon_put32(out+16,0UL); /* BI_RGB */
    icon_put32(out+20,(unsigned long)(xor_bytes+and_bytes));
    xor_dst=out+40U;
    and_dst=xor_dst+xor_bytes;
    for(y=0;y<(unsigned int)size;++y) {
        unsigned char *xrow=xor_dst+((unsigned int)size-1U-y)*(unsigned int)size*4U;
        unsigned char *arow=and_dst+((unsigned int)size-1U-y)*mask_stride;
        for(x=0;x<(unsigned int)size;++x) {
            src=pixels+(y*(unsigned int)size+x)*4U;
            if(src[3]<128U) {
                arow[x/8U]|=(unsigned char)(0x80U>>(x%8U));
                xrow[x*4U+0]=0; xrow[x*4U+1]=0; xrow[x*4U+2]=0; xrow[x*4U+3]=0;
            } else {
                xrow[x*4U+0]=src[0]; xrow[x*4U+1]=src[1];
                xrow[x*4U+2]=src[2]; xrow[x*4U+3]=src[3];
            }
        }
    }
}

/* Emit a code-less pure-resource PE32 DLL containing RT_GROUP_ICON (ID 101)
 * and four uncompressed 32bpp RT_ICON frames (16/32/48/64px, LANG_NEUTRAL).
 * WinCE/WM shell reads icons via LOAD_LIBRARY_AS_DATAFILE / ExtractIconExW
 * without executing any code or modifying the verified PXI resource folder. */
int AppRuntimeIcon_WriteResourceDll(const unsigned char *data,unsigned int len,
        const char *path,const WCHAR *dll_path)
{
    static const int sizes[4] = { 16, 32, 48, 64 };
    unsigned int frame_sizes[4],frame_offs[4];
    unsigned int i,off,rsrc_vsize,rsrc_raw,image_size,total_size;
    unsigned char *pe,*rsrc,*pixels,*grp,*de;
    HANDLE file;
    DWORD written;
    int ico,rc;
    if(!dll_path || !dll_path[0] || icon_parse_format(data,len,path,&ico)) return 1;
    off=368U; /* 304 dir/data-entry table + 64 padded GRPICONDIR (6+4*14=62) */
    for(i=0;i<4;++i) {
        unsigned int mask_stride=((unsigned int)sizes[i]+31U)/32U*4U;
        frame_offs[i]=off;
        frame_sizes[i]=40U+(unsigned int)sizes[i]*(unsigned int)sizes[i]*4U+mask_stride*(unsigned int)sizes[i];
        off+=frame_sizes[i];
    }
    rsrc_vsize=off;
    rsrc_raw=(rsrc_vsize+511U)&~511U;
    image_size=0x1000U+((rsrc_vsize+0xfffU)&~0xfffU);
    total_size=0x200U+rsrc_raw;
    pe=(unsigned char *)calloc(total_size,1);
    pixels=(unsigned char *)malloc(64U*64U*4U);
    if(!pe || !pixels) { free(pe); free(pixels); return 1; }
    /* DOS header */
    icon_put16(pe+0,0x5a4dU);
    icon_put32(pe+0x3c,0x80UL);
    /* PE signature + COFF File Header at 0x80 */
    icon_put32(pe+0x80,0x00004550UL);
#ifdef _WIN32_WCE
    icon_put16(pe+0x84,0x01c2U); /* IMAGE_FILE_MACHINE_THUMB */
#else
    icon_put16(pe+0x84,0x014cU); /* IMAGE_FILE_MACHINE_I386 */
#endif
    icon_put16(pe+0x86,1U);      /* NumberOfSections */
    icon_put16(pe+0x94,0x00e0U); /* SizeOfOptionalHeader */
    icon_put16(pe+0x96,0x2102U); /* EXECUTABLE_IMAGE | 32BIT | DLL */
    /* Optional Header (PE32) at 0x98 */
    icon_put16(pe+0x98,0x010bU); /* PE32 Magic */
    pe[0x9a]=9; pe[0x9b]=0;      /* Linker 9.0 */
    icon_put32(pe+0xa0,(unsigned long)rsrc_raw); /* SizeOfInitializedData */
    icon_put32(pe+0xac,0x1000UL); /* BaseOfCode */
    icon_put32(pe+0xb0,0x1000UL); /* BaseOfData */
    icon_put32(pe+0xb4,0x10000000UL); /* ImageBase */
    icon_put32(pe+0xb8,0x1000UL); /* SectionAlignment */
    icon_put32(pe+0xbc,0x0200UL); /* FileAlignment */
    icon_put16(pe+0xc0,5U);       /* MajorOSVersion */
    icon_put16(pe+0xc8,5U);       /* MajorSubsystemVersion */
    icon_put32(pe+0xd0,(unsigned long)image_size); /* SizeOfImage */
    icon_put32(pe+0xd4,0x0200UL); /* SizeOfHeaders */
#ifdef _WIN32_WCE
    icon_put16(pe+0xdc,9U);       /* IMAGE_SUBSYSTEM_WINDOWS_CE_GUI */
#else
    icon_put16(pe+0xdc,2U);       /* IMAGE_SUBSYSTEM_WINDOWS_GUI */
#endif
    icon_put32(pe+0xe0,0x10000UL);  /* SizeOfStackReserve */
    icon_put32(pe+0xe4,0x1000UL);   /* SizeOfStackCommit */
    icon_put32(pe+0xe8,0x100000UL); /* SizeOfHeapReserve */
    icon_put32(pe+0xec,0x1000UL);   /* SizeOfHeapCommit */
    icon_put32(pe+0xf4,16UL);       /* NumberOfRvaAndSizes */
    /* DataDirectory[2]: Resource Table */
    icon_put32(pe+0x108,0x1000UL);
    icon_put32(pe+0x10c,(unsigned long)rsrc_vsize);
    /* Section Header[0]: .rsrc at 0x178 */
    memcpy(pe+0x178,".rsrc",5);
    icon_put32(pe+0x180,(unsigned long)rsrc_vsize);
    icon_put32(pe+0x184,0x1000UL);
    icon_put32(pe+0x188,(unsigned long)rsrc_raw);
    icon_put32(pe+0x18c,0x0200UL);
    icon_put32(pe+0x19c,0x40000040UL); /* INITIALIZED_DATA | MEM_READ */
    /* .rsrc directory tree at pe + 0x200 */
    rsrc=pe+0x200;
    /* Root (Type) directory @ 0: RT_ICON (3), RT_GROUP_ICON (14) */
    icon_put16(rsrc+14,2U);
    icon_put32(rsrc+16,3UL);  icon_put32(rsrc+20,0x80000000UL|32UL);
    icon_put32(rsrc+24,14UL); icon_put32(rsrc+28,0x80000000UL|80UL);
    /* RT_ICON Name directory @ 32: IDs 1..4 */
    icon_put16(rsrc+32+14,4U);
    for(i=0;i<4;++i) {
        icon_put32(rsrc+32+16+i*8,(unsigned long)(i+1U));
        icon_put32(rsrc+32+20+i*8,0x80000000UL|(104UL+i*24UL));
    }
    /* RT_GROUP_ICON Name directory @ 80: ID 101 */
    icon_put16(rsrc+80+14,1U);
    icon_put32(rsrc+80+16,(unsigned long)APP_RUNTIME_ICON_RES_ID);
    icon_put32(rsrc+80+20,0x80000000UL|200UL);
    /* RT_ICON Language directories @ 104..199 (LANG_NEUTRAL = 0) */
    for(i=0;i<4;++i) {
        icon_put16(rsrc+104+i*24+14,1U);
        icon_put32(rsrc+104+i*24+16,0UL);
        icon_put32(rsrc+104+i*24+20,224UL+i*16UL);
    }
    /* RT_GROUP_ICON Language directory @ 200 (LANG_NEUTRAL = 0) */
    icon_put16(rsrc+200+14,1U);
    icon_put32(rsrc+200+16,0UL);
    icon_put32(rsrc+200+20,288UL);
    /* Data entries @ 224 (4x RT_ICON) and 288 (1x RT_GROUP_ICON) */
    grp=rsrc+304;
    icon_put16(grp+0,0U); icon_put16(grp+2,1U); icon_put16(grp+4,4U);
    for(i=0;i<4;++i) {
        unsigned char *ge=grp+6+i*14;
        if(icon_decode_straight(data,len,ico,pixels,sizes[i])) {
            free(pixels); free(pe); return 1;
        }
        icon_encode_dib(pixels,sizes[i],rsrc+frame_offs[i]);
        ge[0]=(unsigned char)sizes[i];
        ge[1]=(unsigned char)sizes[i];
        ge[2]=0; ge[3]=0;
        icon_put16(ge+4,1U);
        icon_put16(ge+6,32U);
        icon_put32(ge+8,(unsigned long)frame_sizes[i]);
        icon_put16(ge+12,(unsigned int)(i+1U));
        de=rsrc+224+i*16;
        icon_put32(de+0,0x1000UL+(unsigned long)frame_offs[i]);
        icon_put32(de+4,(unsigned long)frame_sizes[i]);
    }
    de=rsrc+288;
    icon_put32(de+0,0x1000UL+304UL);
    icon_put32(de+4,62UL);
    free(pixels);
    file=CreateFileW(dll_path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) { free(pe); return 1; }
    written=0;
    rc=!WriteFile(file,pe,(DWORD)total_size,&written,NULL) || written!=(DWORD)total_size;
    CloseHandle(file);
    free(pe);
    if(rc) DeleteFileW(dll_path);
    return rc;
}

void AppRuntimeIcon_Destroy(HICON *small_icon,HICON *big_icon)
{
    HICON a,b;
    a=small_icon ? *small_icon : NULL; b=big_icon ? *big_icon : NULL;
    if(small_icon) *small_icon=NULL; if(big_icon) *big_icon=NULL;
    if(a) DestroyIcon(a); if(b && b!=a) DestroyIcon(b);
}
