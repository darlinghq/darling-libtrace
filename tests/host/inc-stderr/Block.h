#pragma once
void *_Block_copy(const void *block);
#define Block_copy(block) ((__typeof__(block))_Block_copy((const void *)(block)))
