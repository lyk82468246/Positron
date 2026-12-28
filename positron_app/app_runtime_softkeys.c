#include <string.h>
#include <windows.h>
#include <commctrl.h>
#ifdef _WIN32_WCE
#include <aygshell.h>
#endif
#include "app_runtime_softkeys.h"
#include "app_i18n.h"
#include "resource.h"
#include "../positron_json/positron_json.h"

static int app_softkey_text(const char *s, char out[33], int id)
{
    const unsigned char *p;
    unsigned int n, c, cp, min, extra;
    if (!s || !(n=(unsigned int)strlen(s)) || n>32) return 0;
    p=(const unsigned char *)s;
    while (*p) {
        c=*p++;
        if (id) {
            if (!((c>='A' && c<='Z') || (c>='a' && c<='z') ||
                    (c>='0' && c<='9') || c=='.' || c=='_' || c=='-')) return 0;
        } else {
            if (c<32 || c==127) return 0;
            if (c<128) continue;
            if (c>=194 && c<=223) { cp=c&31; extra=1; min=128; }
            else if (c>=224 && c<=239) { cp=c&15; extra=2; min=2048; }
            else if (c>=240 && c<=244) { cp=c&7; extra=3; min=65536; }
            else return 0;
            while (extra--) {
                if (*p<128 || *p>191) return 0;
                cp=(cp<<6)|(*p++&63);
            }
            if (cp<min || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) return 0;
        }
    }
    memcpy(out,s,n+1);
    return 1;
}

static int app_softkey_items(HANDLE array, AppRuntimeSoftkeyItem *items,
        int min, int max, int *count)
{
    HANDLE item, value;
    int i, type;
    if (PJson_GetType(array)!=PJSON_TYPE_ARRAY) return 0;
    *count=PJson_GetArraySize(array);
    if (*count<min || *count>max) return 0;
    for (i=0;i<*count;++i) {
        item=PJson_GetArrayItem(array,i);
        if (PJson_GetType(item)!=PJSON_TYPE_OBJECT ||
                !app_softkey_text(PJson_GetString(item,"id"),items[i].id,1) ||
                !app_softkey_text(PJson_GetString(item,"label"),items[i].label,0)) return 0;
        value=PJson_GetObject(item,"disabled"); type=PJson_GetType(value);
        if (value && type!=PJSON_TYPE_TRUE && type!=PJSON_TYPE_FALSE) return 0;
        items[i].disabled=type==PJSON_TYPE_TRUE;
        value=PJson_GetObject(item,"checked"); type=PJson_GetType(value);
        if (value && type!=PJSON_TYPE_TRUE && type!=PJSON_TYPE_FALSE) return 0;
        items[i].checked=type==PJSON_TYPE_TRUE;
    }
    return 1;
}

int AppRuntimeSoftkeys_ParseJson(const char *json, unsigned int bytes, AppRuntimeSoftkeys *out)
{
    PJsonParseLimits limits;
    AppRuntimeSoftkeys parsed;
    HANDLE root, left, right, action, items;
    const char *ids[21], *op;
    int ok, n, i, j;
    if (!out) return 0;
    root=NULL; ok=0; n=0;
    memset(&parsed,0,sizeof(parsed));
    limits.size=sizeof(limits); limits.version=PJSON_PARSE_VERSION;
    limits.max_bytes=8192; limits.max_depth=4; limits.max_tokens=256;
    if (PJson_ParseEx(json,bytes,&limits,&root)!=PJSON_PARSE_OK) return 0;
    op=PJson_GetString(root,"op");
    left=PJson_GetObject(root,"left"); right=PJson_GetObject(root,"right");
    action=PJson_GetObject(left,"action"); items=PJson_GetObject(left,"items");
    if (PJson_GetType(root)!=PJSON_TYPE_OBJECT || !op || strcmp(op,"set") ||
            PJson_GetType(left)!=PJSON_TYPE_OBJECT || PJson_GetType(right)!=PJSON_TYPE_OBJECT ||
            !app_softkey_text(PJson_GetString(left,"label"),parsed.left.label,0) ||
            !app_softkey_text(PJson_GetString(right,"label"),parsed.right.label,0) ||
            (!!action==!!items)) goto done;
    if (action) {
        if (!app_softkey_text(PJson_GetStringValue(action),parsed.left.action,1)) goto done;
        parsed.left.has_action=1; ids[n++]=parsed.left.action;
    } else if (!app_softkey_items(items,parsed.left.items,1,8,&parsed.left.count)) goto done;
    if (!app_softkey_items(PJson_GetObject(right,"items"),parsed.right.items,0,12,&parsed.right.count)) goto done;
    for (i=0;i<parsed.left.count;++i) ids[n++]=parsed.left.items[i].id;
    for (i=0;i<parsed.right.count;++i) ids[n++]=parsed.right.items[i].id;
    for (i=0;i<n;++i) for (j=0;j<i;++j) if (!strcmp(ids[i],ids[j])) goto done;
    parsed.configured=1; *out=parsed; ok=1;
done:
    PJson_Free(root);
    return ok;
}

static int app_softkey_populate(HMENU menu, const AppRuntimeSoftkeyItem *items,
        int count, UINT base, int host, int scroll)
{
    WCHAR label[160];
    int i;
    UINT flags;
    if (!menu) return 0;
    for (i=0;i<64;++i) if (!DeleteMenu(menu,0,MF_BYPOSITION)) break;
    for (i=0;i<count;++i) {
        if (!MultiByteToWideChar(CP_UTF8,0,items[i].label,-1,label,160)) return 0;
        flags=MF_STRING | (items[i].disabled ? MF_GRAYED : 0) | (items[i].checked ? MF_CHECKED : 0);
        if (!AppendMenuW(menu,flags,base+i,label)) return 0;
    }
    if (host) {
        if (!AppendMenuW(menu,MF_SEPARATOR,0,NULL)) return 0;
        AppI18n_LoadString(scroll ? APP_TEXT_DPAD_MENU_FOCUS : APP_TEXT_DPAD_MENU_SCROLL,label,160);
        if (!AppendMenuW(menu,MF_STRING,APP_CMD_DPAD_MODE,label)) return 0;
        AppI18n_LoadString(APP_TEXT_MENU_EXIT,label,160);
        if (!AppendMenuW(menu,MF_STRING,APP_CMD_EXIT,label)) return 0;
    }
    return 1;
}

static int app_softkey_slot(HMENU root, UINT slot, HMENU popup, UINT id, WCHAR *label)
{
#ifdef _WIN32_WCE
    MENUITEMINFOW item;
    /* CE5 exports SetMenuItemInfoW, not desktop ModifyMenuW. RemoveMenu
     * preserves the detached popup before changing the submenu field. */
    if (!popup && GetSubMenu(root,(int)slot)) {
        if (!RemoveMenu(root,slot,MF_BYPOSITION) ||
                !InsertMenuW(root,slot,MF_BYPOSITION|MF_STRING,id,label)) return 0;
    }
    memset(&item,0,sizeof(item)); item.cbSize=sizeof(item);
    item.fMask=MIIM_TYPE|MIIM_ID|MIIM_SUBMENU;
    item.fType=MFT_STRING; item.dwTypeData=label;
    item.wID=id; item.hSubMenu=popup;
    return SetMenuItemInfoW(root,slot,TRUE,&item)!=0;
#else
    /* RemoveMenu, unlike DeleteMenu or replacing hSubMenu, preserves the
     * detached popup. Insert a direct slot before updating its text/command. */
    if (!popup && GetSubMenu(root,(int)slot)) {
        if (!RemoveMenu(root,slot,MF_BYPOSITION) ||
                !InsertMenuW(root,slot,MF_BYPOSITION|MF_STRING,id,label)) return 0;
    }
    return ModifyMenuW(root,slot,MF_BYPOSITION|MF_STRING|(popup ? MF_POPUP : 0),
            popup ? (UINT_PTR)popup : id,label)!=0;
#endif
}

int AppRuntimeSoftkeys_Apply(const AppRuntimeSoftkeys *s, HWND hwnd,
        HWND menu_bar, int is_ce5_cmdbar, int scroll, HMENU *saved)
{
    HMENU root, left, right;
    WCHAR ll[33], rl[33];
#ifdef _WIN32_WCE
    TBBUTTONINFO button;
#endif
    if (!s || !s->configured || !saved || !IsWindow(hwnd)) return 0;
    if (!MultiByteToWideChar(CP_UTF8,0,s->left.label,-1,ll,33) ||
            !MultiByteToWideChar(CP_UTF8,0,s->right.label,-1,rl,33)) return 0;
    root=NULL;
#ifdef _WIN32_WCE
    if (!is_ce5_cmdbar) {
        left=(HMENU)SendMessage(menu_bar,SHCMBM_GETSUBMENU,0,APP_CMD_TABS);
        right=(HMENU)SendMessage(menu_bar,SHCMBM_GETSUBMENU,0,APP_CMD_MENU);
        memset(&button,0,sizeof(button)); button.cbSize=sizeof(button); button.dwMask=TBIF_STYLE;
        if (SendMessage(menu_bar,TB_GETBUTTONINFO,APP_CMD_TABS,(LPARAM)&button)<0) return 0;
        if (s->left.has_action) button.fsStyle &= ~TBSTYLE_DROPDOWN;
        else button.fsStyle |= TBSTYLE_DROPDOWN;
        button.dwMask=TBIF_STYLE|TBIF_TEXT; button.pszText=ll;
        if (!SendMessage(menu_bar,TB_SETBUTTONINFO,APP_CMD_TABS,(LPARAM)&button)) return 0;
        button.dwMask=TBIF_TEXT; button.pszText=rl;
        if (!SendMessage(menu_bar,TB_SETBUTTONINFO,APP_CMD_MENU,(LPARAM)&button)) return 0;
        if (!s->left.has_action && !app_softkey_populate(left,s->left.items,s->left.count,APP_CMD_PXI_LEFT_ITEM_BASE,0,scroll)) return 0;
        return app_softkey_populate(right,s->right.items,s->right.count,APP_CMD_PXI_RIGHT_ITEM_BASE,1,scroll);
    }
    root=CommandBar_GetMenu(menu_bar,0);
#else
    (void)menu_bar; (void)is_ce5_cmdbar;
    root=GetMenu(hwnd);
#endif
    if (!root) return 0;
    left=GetSubMenu(root,0); right=GetSubMenu(root,1);
    if (!*saved) *saved=left;
    if (!*saved || !right) return 0;
    if (s->left.has_action) {
        if (!app_softkey_slot(root,0,NULL,APP_CMD_PXI_LEFT_ACTION,ll)) return 0;
    } else {
        if (!app_softkey_populate(*saved,s->left.items,s->left.count,APP_CMD_PXI_LEFT_ITEM_BASE,0,scroll) ||
                !app_softkey_slot(root,0,*saved,0,ll)) return 0;
    }
    if (!app_softkey_populate(right,s->right.items,s->right.count,APP_CMD_PXI_RIGHT_ITEM_BASE,1,scroll) ||
            !app_softkey_slot(root,1,right,0,rl)) return 0;
#ifdef _WIN32_WCE
    CommandBar_DrawMenuBar(menu_bar,0);
#else
    DrawMenuBar(hwnd);
#endif
    return 1;
}

int AppRuntimeSoftkeys_FindCommand(const AppRuntimeSoftkeys *s, UINT cmd, char out[33])
{
    const AppRuntimeSoftkeyItem *item;
    if (!s || !s->configured || !out) return 0;
    if (s->left.has_action && (cmd==APP_CMD_PXI_LEFT_ACTION || cmd==APP_CMD_TABS)) {
        strcpy(out,s->left.action); return 1;
    }
    item=NULL;
    if (!s->left.has_action && cmd>=APP_CMD_PXI_LEFT_ITEM_BASE && cmd<APP_CMD_PXI_LEFT_ITEM_BASE+(UINT)s->left.count)
        item=&s->left.items[cmd-APP_CMD_PXI_LEFT_ITEM_BASE];
    if (cmd>=APP_CMD_PXI_RIGHT_ITEM_BASE && cmd<APP_CMD_PXI_RIGHT_ITEM_BASE+(UINT)s->right.count)
        item=&s->right.items[cmd-APP_CMD_PXI_RIGHT_ITEM_BASE];
    if (!item || item->disabled) return 0;
    strcpy(out,item->id); return 1;
}
