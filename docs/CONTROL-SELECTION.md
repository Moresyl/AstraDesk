# 只找到一个“保存”，就能点它吗？

测试要修改通知设置。页面上有两个“保存”，一个属于个人资料，另一个属于通知设置。给第二个按钮多包一层 `div`，原来能报出重复匹配的选择器就可能安静地选中错误目标。

## 复现

把下面的内容保存为 `save.html`，用浏览器打开。按钮只改页面提示，不发送数据。

```html
<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<title>两处保存</title>
<fieldset>
  <legend>个人资料</legend>
  <button type="button">保存</button>
</fieldset>
<fieldset>
  <legend>通知设置</legend>
  <div><button type="button">保存</button></div>
</fieldset>
<output>还未保存</output>
<script>
  for (const button of document.querySelectorAll('button')) {
    button.addEventListener('click', () => {
      const group = button.closest('fieldset').querySelector('legend')
      document.querySelector('output').textContent = '已保存' + group.textContent
    })
  }
</script>
</html>
```

打开开发者工具，在控制台比较两次查询。

```js
document.querySelectorAll('body > fieldset > button').length // 1
document.querySelectorAll('fieldset button').length          // 2
```

第一条查询漏了多包一层的按钮。就算断言命中数等于 1，点它也会得到“已保存个人资料”。改用第二条查询再取第一个，同样会保存个人资料。

## 先限定要操作的分组

用 [fieldset 和 legend](https://www.w3.org/WAI/tutorials/forms/grouping/) 为相关控件分组。这个例子里，浏览器的无障碍树公开了“个人资料”和“通知设置”两个具名组，两个按钮的名称仍然都是“保存”。

下面是用 [Playwright 组合定位器](https://playwright.dev/docs/locators#matching-inside-a-locator) 的写法。假定 Playwright Test 已经打开示例页，且已导入 `expect`。

```js
const notifications = page.getByRole('group', { name: '通知设置', exact: true })
const save = notifications.getByRole('button', { name: '保存', exact: true })
await save.click()
await expect(page.locator('output')).toHaveText('已保存通知设置')
```

把两段 `fieldset` 的顺序交换，再跑一遍。按顺序取第一个会改变目标，按组名定位仍应得到“已保存通知设置”。还可以在通知组内再加一个“保存”，此时应让 [严格匹配检查](https://playwright.dev/docs/locators#strictness) 拒绝点击。不要用 `.first()` 消掉这个错误。

## 桌面自动化也会漏掉同名目标

AstraDesk 通过 Windows UI Automation 读取控件。这里会遇到另一种范围限制。为了控制耗时，扫描有深度和数量上限。假设扫描到了一个匹配项，另一个藏在未展开的子树里，直接按匹配数判断就会误操作。DOM 层级、浏览器无障碍树和 Windows 控件树各有自己的结构，不能拿上面 HTML 的嵌套层数推算 Windows 的扫描深度。

[修复和回归测试](https://github.com/Moresyl/AstraDesk/commit/df85571c0d4ab7b1a0f485d89fcbae74242f34d3) 把两种情况分开处理。

| 观察结果 | 下一步 |
|---|---|
| 只读扫描返回 `depthLimitReached=true` | 已到边界，可能还有子控件。按需增加 `maxDepth` 再检查 |
| 操作前仅命中一项，但发现边界外仍有可访问的子控件，或扫描不完整 | 返回 `incomplete_tree`，不执行操作 |
| 已命中多个同名控件 | 返回 `ambiguous`，核对目标窗口和控件的 `automationId` |

原生回归测试把扫描深度设为 0，只读时能看到一个根窗口。对同一个窗口请求操作时，实现发现下方仍有控件，拒绝执行。另一个用例覆盖了完整扫描中存在两个同名按钮的情况。详见 [MCP 控件操作说明](MCP.md)。

写这类测试时，试着交换两个按钮的位置。断言还能证明刚才保存的是通知设置吗？
