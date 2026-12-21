    AREA |.text|, CODE, READONLY, ALIGN=2

    EXPORT ExynosSmcCall

ExynosSmcCall PROC
    smc #0
    ret
    ENDP

    END
