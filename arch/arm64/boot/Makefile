#
# arch/arm64/boot/Makefile
#
# This file is included by the global makefile so that you can add your own
# architecture-specific flags and dependencies.
#
# This file is subject to the terms and conditions of the GNU General Public
# License.  See the file "COPYING" in the main directory of this archive
# for more details.
#
# Copyright (C) 2012, ARM Ltd.
# Author: Will Deacon <will.deacon@arm.com>
#
# Based on the ia64 boot/Makefile.
#

OBJCOPYFLAGS_Image :=-O binary -R .note -R .note.gnu.build-id -R .comment -S

targets := Image Image.bz2 Image.gz Image.lz4 Image.lzma Image.lzo \
	Image.zst Image.xz image.fit

$(obj)/Image: vmlinux FORCE
	$(call if_changed,objcopy)

$(obj)/Image.bz2: $(obj)/Image FORCE
	$(call if_changed,bzip2)

$(obj)/Image.gz: $(obj)/Image FORCE
	$(call if_changed,gzip)

$(obj)/Image.lz4: $(obj)/Image FORCE
	$(call if_changed,lz4)

$(obj)/Image.lzma: $(obj)/Image FORCE
	$(call if_changed,lzma)

$(obj)/Image.lzo: $(obj)/Image FORCE
	$(call if_changed,lzo)

$(obj)/Image.zst: $(obj)/Image FORCE
	$(call if_changed,zstd)

$(obj)/Image.xz: $(obj)/Image FORCE
	$(call if_changed,xzkern)

$(obj)/image.fit: $(obj)/Image $(obj)/dts/dtbs-list FORCE
	$(call if_changed,fit)

EFI_ZBOOT_PAYLOAD	:= Image
EFI_ZBOOT_BFD_TARGET	:= elf64-littleaarch64
EFI_ZBOOT_MACH_TYPE	:= ARM64
EFI_ZBOOT_FORWARD_CFI	:= $(CONFIG_ARM64_BTI_KERNEL)

EFI_ZBOOT_OBJCOPY_FLAGS	= --add-symbol zboot_code_size=0x$$( \
				$(NM) vmlinux|grep _kernel_codesize|cut -d' ' -f1)

include $(srctree)/drivers/firmware/efi/libstub/Makefile.zboot

# -----------------------------------------------------------------------------
# Image.gz-dtb：Image.gz + 本机型 dtb 的拼接体（CAF 传统形态）
#
# ⚠️ CAF 的 ABL 并不扫描 kernel 尾部来找 DTB —— 它从 **boot.img 的 dt 区**
#    按 msm-id/board-id 挑一个放进 x0。真正让我们的 DTB 生效的是
#    ci/mkflashable.sh 里的 ak3-oppo-replace-dt.sh（刷机时替换 $SPLITIMG/dt）。
#    保留这条规则只是为了产物形态与 4.9/4.19/6.12 一致，且无害。
#
# 必须只拼本机型的 dtb：如果图省事用 `find ... -name '*.dtb'` 全树拼，
# 会把 400+ 个其它厂商的 dtb（小米 / 摩托罗拉 / 其它高通平台）一起塞进去，
# 产物从 16MB 涨到几十 MB，而 CAF 的 ABL 是按顺序扫描找第一个匹配的，
# 混进别的机型有挑错的风险。
#
# 机型选择：
#   · 默认仍是 R9s + R9sk（原来的调用和产物不变）；
#   · A57 构建用 make ... OPPO_VARIANT=a57 Image.gz-dtb，只拼
#     msm8937-oppo-a57.dtb —— A57 的 SoC 是 MSM8940，与 MSM8953 的 dtb
#     绝不能出现在同一份镜像里。
#   · OPPO_DTB_EXTRA 可追加本次要拼的 dtb 名（CI 用 make 变量传入），
#     这样 workflow 里选哪个机型，Makefile 就只拼哪些，不会漏也不会混。
# -----------------------------------------------------------------------------
OPPO_VARIANT ?= r9s

ifeq ($(OPPO_VARIANT),a57)
CAF_DTB_NAMES := msm8937-oppo-a57.dtb
else
CAF_DTB_NAMES := msm8953-oppo-r9s.dtb msm8953-oppo-r9sk.dtb
endif
CAF_DTB_NAMES += $(OPPO_DTB_EXTRA)
CAF_DTB_OBJS  = $(addprefix $(obj)/dts/qcom/, $(CAF_DTB_NAMES))

targets += Image.gz-dtb

$(obj)/Image.gz-dtb: $(obj)/Image.gz $(CAF_DTB_OBJS) FORCE
	$(Q)set -e; \
	cat $(obj)/Image.gz > $@.tmp; \
	for d in $(CAF_DTB_OBJS); do \
		if [ ! -f "$$d" ]; then \
			echo "ERROR: 缺少 $$d，请先 make dtbs" >&2; \
			rm -f $@.tmp; exit 1; \
		fi; \
		cat $$d >> $@.tmp; \
	done; \
	mv $@.tmp $@; \
	echo "  Image.gz-dtb: Image.gz + $(words $(CAF_DTB_OBJS)) 个 dtb"
