# FF_VF_GRANULATE English
(Italiano più sotto)  

A deterministic FFMPEG Filter (Video Granulator) that granulates past frames into the current frame.  
Each grain has its own independent struct that keeps track of its position and duration.  
The filter supports 8-bit planar YUV 4:2:0, 4:2:2, 4:4:4; 10-bit planar YUV 4:2:0, 4:2:2, 4:4:4; 8-bit grayscale; 10-bit grayscale; RGB24; BGR24.

![rapid_dither_full](https://github.com/gianPa0I0/granuli/blob/figure/rapid_dither_full.GIF?raw=true)  
n_grains=4    buffer=600    duration=1    mode=3    grain_w/h=0  

![small_feedback](https://github.com/gianPa0I0/granuli/blob/figure/small_feedback.GIF?raw=true)  
n_grains=250000    buffer=20    feedback=1    duration=7    grain_rate=2    jitter=1    mode=1    pos_lock=1    grain_w=2    grain_h=41    zoom=2    static_time=4  

![small_feedback](https://github.com/gianPa0I0/granuli/blob/figure/fullscreen_chroma.gif?raw=true)  
n_grains=10    buffer=80    duration=20    jitter=4    mode=3    grain_w/h=0    ghosting=2  

A GUI version developed by cranio_is_thinking is available in the release section

## Files

- `vf_granulate.c` -> the filter itself

## FFmpeg compilation

Copy `vf_granulate.c` in `libavfilter/` add record to
`allfilters.c` "extern const FFFilter ff_vf_granulate;"
and to `Makefile` "OBJS-$(CONFIG_GRANULATE_FILTER) += vf_granulate.o".
Go back to ffmpeg root and send command "./configure" and then "make".

## Parameters and usage

`n_grains` : Set the number of grains per frame [UINT 0 - 2^24] [default 1]. Set to 0 at initialization to pass frames through unchanged.  
When changed at runtime, if the new value is bigger than the one given at initialization, n_grains is reduced to the initialization value. This is also true for value 0 at initialization.  
When lowered at runtime, the left-out grains will simply be not drawn. Their properties will still be evaluated every cycle.

`buffer` : Set the size of the buffer of frames (FIFO)(Includes current frame) [UINT 1 - 2^12] [default 8]  
A large buffer requires a lot of memory.  
With a buffer of 1 only the current frame is buffered and used for grain generation (in-frame-granulation). The bigger the buffer the more frames in the past are stored.

`feedback` : Feeds the result of the granulation in the current buffer position [UINT 0 - 1] [default 0]  
When activated the filter copies the entire frame an additional time at the end of each filter_frame call to store the effect of the granulation in the buffer.  
If deactivated the buffer will, after a complete cycle, be clean of fed back frames.

`duration` : Set the maximum number of output frames before each grain chooses a new starting frame from the buffer [UINT 0 - UINT_MAX] default [1]  
This timer is independent of the grain's spatial position  
During the buffer warm-up, each new selection starts from a frame already in the buffer. The first selection starts from the first input frame. With the default @code{grain_rate=1} all grains are generated from the current input frame until the next re-positioning.

`grain_rate` : Set the number of frames for which a grain holds the same position in the buffer [UINT 1 - 2^12] [default 1]  
A new source selection can cut the hold short.  
A held slot can change contents if the input overwrites it.

`jitter` : Set the chance of renewing a grain early (only works with duration > 1) [UINT 0 - 12] [default 0]

`mode` : Set the type of granulation  
    0 = pixel : rectangular grains [default]  
    1 = interlaced h : granulates every other line  
    2 = interlaced v : granulates every other column  
    3 = dither : sets random interlacing of granulated pixels and original pixels  

`ghosting` : Sets components separation  
    0 = no ghosting : no ghosting [default]  
    1 = luma ghosting : only luma granulation  
    2 = chroma ghosting : only chroma granulation  

`pos_lock` : Locks the position of the grains to the relative position in the origin buffered frame [UINT 0 - 1] [default 0]

`grain_w` : Set the width of the grains - If set to 0, each grain will have the width of the INPUT frame [UINT 0 - 2^14] [default 0]

`grain_h` : Set the height of the grains - If set to 0, each grain will have the height of the INPUT frame [UINT 0 - 2^14] [default 0]

`zoom` : Set the amount of zoom applied to the grains [UINT 0 - 12] [default 0]  
The zoom grows exponentially each step (2^zoom). 0 means off.

`zoom_time` : Set how often, in frames, zoom offsets are reset [UINT 0 - UINT_MAX] [default 0]

`static_time` : Set how often, in frames, zoom offsets are reset [UINT 0 - UINT_MAX] [default 0]  
Resets occur at multiples of this value in the filter's frame count, starting from zero. A change to the effective grain size also resets the positions.

`seed` : Set the seed for the internal AVlfg - If -1, the seed is generated randomly [INT64 -1 - UINT32_MAX] [default -1]

## Commands

Filter usage:  
./ffmpeg -i "video path" -vf "granulate=parameter1=x:parameter2=y..." "output path"  
For live direct Output:  
./ffmpeg -stream_loop -1 -re -i "video path" -vf "granulate=parameter1=x:parameter2=y..." -f matroska - | (program to handle output es. cvlc) -  
The following parameters can be modulated at runtime  
`n_grains` `feedback` `duration` `grain_rate` `jitter` `mode` `ghosting` `pos_lock` `grain_w` `grain_h` `zoom` `zoom_time` `static_time`  
To modulate a parameter runtime, press `c` on the ffmpeg interface and write:  
`granulate (time to wait "-1" for ASAP) "param" "value"`  Press enter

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

`n_grains` : Numero di grani per frame [UINT 0 - 2^24] [default 1]

`buffer` : Numero di frame archiviati nel buffer fifo [UINT 1 - 2^12] [default 8]

`feedback` : Salva il risultato della granulazione nell'attuale posizione del buffer [UINT 0 - 1] [default 0]

`duration` : Durata, in frame, dei grani [UINT 0 - UINT_MAX] [default 1]

`grain_rate` : Numero di frame per i quali un grano mantiene la stessa posizione nel buffer [UINT 1 - 2^12] [default 1]

`jitter` : Quantità di jitter applicato alla durata dei grani (solo per grani di durata maggiore di 1) [UINT 0 - 12] [default 0]

`mode` : Tipo di grani da usare  
    0 = pixel : grani interi [default]  
    1 = interlaced h : grani a righe alterne  
    2 = interlaced v : grani a colonne alterne  
    3 = dither : grani che alternano pixel originali e granulati in modo casuale  

`ghosting` : Divisione dei componenti  
    0 = no ghosting : nessun ghosting [default]  
    1 = luma ghosting : solo componente luma usata per granulare  
    2 = chroma ghosting : solo componente chroma usata per granulare 

`pos_lock` : Blocca la posizione dei grani alla posizione nel frame del buffer di origine [UINT 0 - 1] [default 0]

`grain_w` : Larghezza in pixel di ogni grano [UINT 0 - 2^14] [default 0]

`grain_h` : Altezza in pixel di ogni grano  [UINT 0 - 2^14] [default 0]  

*Se w o h sono a zero, seguiranno le rispettive dimensioni del frame di input

`zoom` : Zoom sul grano [UINT 0 - 12] [default 0]

`zoom_time` : Numero di frame per i quali l'offset dei grani zoomati rimane fisso [UINT 0 - UINT_MAX] [default 0]

`static_time` : Numero di frame prima del reset delle coordinate dei grain [UINT 0 - UINT_MAX] [default 0]

`seed` : Seed per AVlfg, quando -1 casuale [INT64 -1 - UINT32_MAX] [default -1]

## Comandi

Per usare il filtro:  
./ffmpeg -i "path file di input" -vf "granulate=parametro1=x:parametro2=y..." "path di output"  
Per usare il filtro con Output diretto in riproduzione:  
./ffmpeg -stream_loop -1 -re -i "path file di input" -vf "granulate=parameter1=x:parameter2=y..." -f matroska - | (programma di gestione output es. cvlc) -  
I seguenti parametri sono modulabili runtime:  
`n_grains` `feedback` `duration` `grain_rate` `jitter` `mode` `ghosting` `pos_lock` `grain_w` `grain_h` `zoom` `zoom_time` `static_time`  
Per modifica runtime premere `c` sull'interfaccia ffmpeg e scrivere:  
`granulate (time to wait "-1" for ASAP) "param" "value"` Premere invio
