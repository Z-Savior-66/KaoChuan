"""Extract compact structural points from the referenced ADS screenshots.

Screenshots stay in the existing evidence cache. No item icons or background
photo patches are embedded in the application. This is reference construction,
not an independent accuracy evaluation.
"""
from pathlib import Path
import json
import numpy as np
from PIL import Image,ImageFilter
ROOT=Path(__file__).resolve().parents[3]
WORK=ROOT/'build/local-release/pipeline-checks/nov15-features/optic-references'
CASES=[
 ('Classic1','1x_HCOG_View.jpg',(-5,-5,5,5),'posts'),
 ('Holo1','1x_Holo_View.jpg',(-28,-28,28,28),'ring'),
 ('Variable12','1x-2x_Holo_View.jpg',(-26,-26,26,26),'ring'),
 ('Variable12','1x-2x_Holo_View2.jpg',(-28,-28,28,28),'ring'),
 ('Bruiser2','2x_HCOG_View.jpg',(-14,-9,14,35),''),
 ('Variable24','2x-4x_AOG_View.jpg',(-32,-32,32,40),''),
 ('Variable24','2x-4x_AOG_View2.jpg',(-32,-32,32,40),''),
 ('Ranger3','3x_HCOG_View.jpg',(-100,-10,100,65),''),
 ('AmbiguousSniper','6x_Sniper_View.jpg',(-124,-124,124,90),''),
 ('AmbiguousSniper','4x-8x_Sniper_View.jpg',(-124,-124,124,90),''),
 ('AmbiguousSniper','4x-8x_Sniper_View2.jpg',(-124,-124,124,90),'')]
def points(mask,weight,step,limit):
    cells={}
    for y,x in zip(*np.nonzero(mask)):
        cell=(x//step,y//step)
        if cell not in cells or weight[y,x]>cells[cell][0]:cells[cell]=(weight[y,x],x-160,y-160)
    values=sorted(cells.values(),key=lambda p:(p[2],p[1]))
    if len(values)>limit:values=[values[int(i*len(values)/limit)] for i in range(limit)]
    return [(x,y) for _,x,y in values]
def main():
    lines=['// Generated from ADS reference shapes; see optic-references/manifest.json.',
        '#pragma once','#include "optic_scope_state.h"','#include <span>',
        'namespace control::optic_detail {',
        'struct FeaturePoint {short x,y;};',
        'struct Prototype {OpticKind kind;std::span<const FeaturePoint> color,edges,empty;};']
    metadata=[]
    yy,xx=np.mgrid[-160:160,-160:160]
    for index,(kind,file,rect,aux) in enumerate(CASES):
        a=np.array(Image.open(WORK/file).convert('RGB'),dtype=np.float32);cy,cx=a.shape[0]//2,a.shape[1]//2
        a=a[cy-160:cy+160,cx-160:cx+160];r,g,b=a[:,:,0],a[:,:,1],a[:,:,2]
        opponent=np.clip(r-(g+b)*.5+128,0,255).astype('uint8')
        background=np.asarray(Image.fromarray(opponent).filter(ImageFilter.MedianFilter(15)),dtype=float)
        signal=opponent.astype(float)-background
        area=(xx>=rect[0])&(xx<=rect[2])&(yy>=rect[1])&(yy<=rect[3])
        if kind=='AmbiguousSniper':area&=(np.abs(xx)<7)|(np.abs(yy)<7)
        mask=area&(signal>2)&(r>g+3)&(r>b+3)
        cp=points(mask,signal,2,128)
        if len(cp)<3:raise RuntimeError((file,'insufficient reticle structure',len(cp)))
        gray=(a[:,:,0]*.299+a[:,:,1]*.587+a[:,:,2]*.114)
        gradient=np.hypot(np.gradient(gray,axis=0),np.gradient(gray,axis=1))
        edges=np.zeros_like(mask)
        if aux=='ring':edges=(xx*xx+yy*yy>65**2)&(xx*xx+yy*yy<155**2)&(yy<30)
        if aux=='posts':edges=(np.abs(xx)>45)&(np.abs(xx)<90)&(yy>-65)&(yy<55)
        ep=points(edges&(gradient>22),gradient,4,96)
        expanded=np.asarray(Image.fromarray(mask.astype('uint8')*255).filter(ImageFilter.MaxFilter(9)))>0
        empty=area&~expanded
        np_=points(empty,empty.astype(int),8,48)
        if kind!='AmbiguousSniper':np_ += [(0,y) for y in range(-120,-44,6)]
        for name,data in [('color',cp),('edges',ep),('empty',np_)]:
            if not data:lines.append(f'inline constexpr std::span<const FeaturePoint> {name}{index}{{}};')
            else:lines.append(f'inline constexpr FeaturePoint {name}{index}[]={{'+','.join('{%d,%d}'%p for p in data)+'};')
        metadata.append(dict(index=index,kind=kind,file=file,color=len(cp),edges=len(ep),empty=len(np_)))
    lines.append('inline constexpr Prototype prototypes[]={')
    for item in metadata:
        i=item['index'];lines.append(f'{{OpticKind::{item["kind"]},color{i},edges{i},empty{i}}},')
    lines+=['};','}']
    (ROOT/'Apotheosis/src/control/optic_prototypes.h').write_text('\n'.join(lines)+'\n',encoding='utf-8')
    (WORK/'prototype-construction.json').write_text(json.dumps(metadata,indent=2),encoding='utf-8')
    print(json.dumps(metadata,indent=2))
if __name__=='__main__':main()
