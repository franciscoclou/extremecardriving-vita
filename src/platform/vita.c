#include "platform/platform.h"

#include <psp2/common_dialog.h>
#include <psp2/message_dialog.h>
#include <string.h>
#include <vitaGL.h>

static int s_gl_inited;

void ecd_vita_show_error(const char *msg)
{
    SceMsgDialogUserMessageParam user;
    SceMsgDialogParam param;

    if (!s_gl_inited) {
        vglInitExtended(0, 960, 544, 0x100000, SCE_GXM_MULTISAMPLE_NONE);
        s_gl_inited = 1;
    }
    memset(&user, 0, sizeof(user));
    user.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
    user.msg = (const SceChar8 *)msg;
    sceMsgDialogParamInit(&param);
    param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = &user;
    if (sceMsgDialogInit(&param) < 0)
        return;
    while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);
    }
    sceMsgDialogTerm();
}
