# FF_VF_GRANULATE Italiano

Filtro FFMPEG (Granulatore Video) che granula frame precedenti in quello attuale,
Progetto Tesi Triennale IUAV Arti Multimediali  

Release con GUI sviluppato da cranio_is_thinking in release

## Files

- `vf_granulate.c` -> implementazione del filtro

## Integrazione in FFmpeg

Copiare `vf_granulate.c` in `libavfilter/` e aggiungere la voce in
`allfilters.c` "extern const FFFilter ff_vf_granulate;"
e nel `Makefile` "OBJS-$(CONFIG_GRANULATE_FILTER) += vf_granulate.o".
Nella root di ffmpeg, mandare comando "./configure" e poi "make".

## Parametri e utilizzo

`n_grains` : numero di grani per frame [UINT 0 - 2^24] [default 1]

`buffer` : numero di frame archiviati nel buffer fifo [UINT 1 - 8192] [default 8]

`feedback` : salva il risultato della granulazione nell'attuale posizione del buffer [UINT 0 - 1] [default 0]

`duration` : durata, in frame, dei grani [UINT 0 - UINT_MAX] [default 1]

`grain_rate` : numero di frame per i quali un grano mantiene la stessa posizione nel buffer [UINT 1 - 8192] [default 1]

`jitter` : quantità di jitter applicato alla durata dei grani (solo per grani di durata maggiore di 1) [UINT 0 - 9] [default 0]

`mode` : tipo di grani da usare  
    0 = pixel : grani interi [default]  
    1 = interlaced h : grani a righe alterne  
    2 = interlaced v : grani a colonne alterne  
    3 = dither : grani che alternano pixel originali e granulati in modo casuale  

`ghosting` : divisione dei componenti  
    0 = no ghosting : nessun ghosting [default]  
    1 = luma ghosting : solo componente luma usata per granulare  
    2 = chroma ghosting : solo componente chroma usata per granulare 

`pos_lock` : blocca la posizione dei grani alla posizione nel frame del buffer di origine [UINT 0 - 1] [default 0]

`grain_w` : larghezza in pixel di ogni grano [UINT 0 - 8192] [default 0]

`grain_h` : altezza in pixel di ogni grano  [UINT 0 - 8192] [default 0]  

*Se w o h sono a zero, seguiranno le rispettive dimensioni dell'INPUT FILE

`zoom` : zoom sul grano [UINT 1 - 256] [default 1]

`zoom_time` : numero di frame per i quali l'offset dei grani zoomati rimane fisso [UINT 0 - UINT_MAX] [default 0]

`static_time` : numero di frame prima del reset delle coordinate dei grain [UINT 0 - UINT_MAX] [default 0]

`seed` : seed per AVlfg, quando -1 casuale [INT64 -1 - UINT32_MAX] [default -1]

## Comandi

Per usare il filtro:  
./ffmpeg -i "path file di input" -vf "granulate=parametro1=x:parametro2=y..." "path di output"  
Per usare il filtro con Output diretto in riproduzione:  
./ffmpeg -stream_loop -1 -re -i "path file di input" -vf "granulate=parameter1=x:parameter2=y..." -f matroska - | (programma di gestione output es. cvlc) -  
I seguenti parametri sono modulabili runtime:  
`feedback` `duration` `grain_rate` `jitter` `mode` `ghosting` `pos_lock` `grain_w` `grain_h` `zoom` `zoom_time` `static_time`  
Per modifica runtime premere `c` sull'interfaccia ffmpeg e scrivere:  
`granulate (time to wait "-1" for ASAP) "param" "value"` Premere invio


# FF_VF_GRANULATE English

FFMPEG Filter (Video Granulator) that granulates past frames in current frame  

A GUI version developed by cranio_is_thinking is available in the release section

## Files

- `vf_granulate.c` -> the filter itself

## FFmpeg compilation

Copy `vf_granulate.c` in `libavfilter/` add record to
`allfilters.c` "extern const FFFilter ff_vf_granulate;"
and to `Makefile` "OBJS-$(CONFIG_GRANULATE_FILTER) += vf_granulate.o".
Go back to ffmpeg root and send command "./configure" and then "make".

## Parameters and usage

`n_grains` : number of grains per frame [UINT 0 - 2^24] [default 1]

`buffer` : fifo - number of frames archived [UINT 1 - 8192] [default 8]

`feedback` : feeds the effect of the granulation to the currently indexed buffer position [UINT 0 - 1] [default 0]

`duration` : set the duration, in frames, of grains [UINT 0 - UINT_MAX] default [1]

`grain_rate` : set the number of frames for which a grain keeps the same position in the buffer. This effectively sets the frame rate of the grains [UINT 1 - 8192] [default 1]

`jitter` : set the amount of jitter applied to grain duration (applied only to grains of duration > 1) [UINT 0 - 9] [default 0]

`mode` : type of grains  
    0 = pixel : rectangular grains [default]  
    1 = interlaced h : granulates every other line  
    2 = interlaced v : granulates every other column  
    3 = dither : sets random interlacing of granulated pixels and original pixels  

`ghosting` : isolate components  
    0 = no ghosting : no ghosting [default]  
    1 = luma ghosting : only luma granulation  
    2 = chroma ghosting : only chroma granulation  

`pos_lock` : locks the position of the grains to the relative position in the source buffered frame [UINT 0 - 1] [default 0]

`grain_w` : width of each grains in pixels [UINT 0 - 8192] [default 0]

`grain_h` : height of each grain in pixels [UINT 0 - 8192] [default 0]  

*When w or h are set to zero, they will follow the respective size of the INPUT FILE

`zoom` : in-grain-zoom [UINT 1 - 256] [default 1]

`zoom_time` : number of frames before zoom offsets are reset [UINT 0 - UINT_MAX] [default 0]

`static_time` : number of frames before grain positions are reset [UINT 0 - UINT_MAX] [default 0]

`seed` : set seed for AVlfg, random when -1 [INT64 -1 - UINT32_MAX] [default -1]

## Commands

Filter usage:  
./ffmpeg -i "video path" -vf "granulate=parameter1=x:parameter2=y..." "output path"  
For live direct Output:  
./ffmpeg -stream_loop -1 -re -i "video path" -vf "granulate=parameter1=x:parameter2=y..." -f matroska - | (program to handle output es. cvlc) -  
The following parameters can be modulated runtime  
`feedback` `duration` `grain_rate` `jitter` `mode` `ghosting` `pos_lock` `grain_w` `grain_h` `zoom` `zoom_time` `static_time`  
To modulate a parameter runtime, press `c` on the ffmpeg interface and write:  
`granulate (time to wait "-1" for ASAP) "param" "value"`  Press enter
